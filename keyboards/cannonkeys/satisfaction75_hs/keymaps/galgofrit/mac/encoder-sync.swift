// encoder-sync: switch the Satisfaction75 encoder between MIDI (Focusrite
// Control 2) and system volume, following the macOS default output device.
//
//   output is a Focusrite interface  -> encoder MID (sends MIDI CC 61)
//   any other output                 -> encoder VOL (volume keys)
//
// Sends raw HID packet 0x0B 'E' 'N' 'C' <0|1> on the keyboard's VIA interface
// (see via_command_kb in keymap.c) whenever the output changes and whenever
// the keyboard connects. Also reports the output's volume/mute as
// 0x0B 'L' 'V' 'L' <percent> <muted> whenever they change, for the keyboard's
// level bar in VOL mode, and keeps the keyboard's clock set to the Mac's local
// time (0x0B 'T' 'I' 'M' ...) on connect, hourly, and when the clock or time
// zone changes. Runs as a LaunchAgent; see install.sh.

import AudioToolbox
import CoreAudio
import Foundation
import IOKit.hid

let keyboardVID = 0xCA04
let keyboardPID = 0x0011
let rawUsagePage = 0xFF60
let rawUsage = 0x61
let midiManufacturers = ["Focusrite"]

func log(_ message: String) {
    let stamp = ISO8601DateFormatter().string(from: Date())
    print("\(stamp) \(message)")
    fflush(stdout)
}

// MARK: - Audio

func defaultOutputDevice() -> AudioObjectID? {
    var device = AudioObjectID(kAudioObjectUnknown)
    var size = UInt32(MemoryLayout<AudioObjectID>.size)
    var address = AudioObjectPropertyAddress(
        mSelector: kAudioHardwarePropertyDefaultOutputDevice,
        mScope: kAudioObjectPropertyScopeGlobal,
        mElement: kAudioObjectPropertyElementMain)
    let status = AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &size, &device)
    return status == noErr && device != kAudioObjectUnknown ? device : nil
}

func stringProperty(_ device: AudioObjectID, _ selector: AudioObjectPropertySelector) -> String {
    var value: Unmanaged<CFString>?
    var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
    var address = AudioObjectPropertyAddress(
        mSelector: selector,
        mScope: kAudioObjectPropertyScopeGlobal,
        mElement: kAudioObjectPropertyElementMain)
    guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, &value) == noErr, let value else { return "" }
    return value.takeRetainedValue() as String
}

/// true = MID, false = VOL
func wantMidi() -> (Bool, String) {
    guard let device = defaultOutputDevice() else { return (false, "unknown") }
    let name = stringProperty(device, kAudioObjectPropertyName)
    let maker = stringProperty(device, kAudioObjectPropertyManufacturer)
    return (midiManufacturers.contains(where: { maker.localizedCaseInsensitiveContains($0) }), name)
}

// MARK: - Volume

let volumeAddress = AudioObjectPropertyAddress(
    mSelector: kAudioHardwareServiceDeviceProperty_VirtualMainVolume,
    mScope: kAudioDevicePropertyScopeOutput,
    mElement: kAudioObjectPropertyElementMain)
let muteAddress = AudioObjectPropertyAddress(
    mSelector: kAudioDevicePropertyMute,
    mScope: kAudioDevicePropertyScopeOutput,
    mElement: kAudioObjectPropertyElementMain)

/// Volume in percent and mute state, or nil if macOS can't set this device's volume.
func volumeState(_ device: AudioObjectID) -> (UInt8, Bool)? {
    var address = volumeAddress
    guard AudioObjectHasProperty(device, &address) else { return nil }
    var volume = Float32(0)
    var size = UInt32(MemoryLayout<Float32>.size)
    guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, &volume) == noErr else { return nil }

    var muted = UInt32(0)
    var muteAddr = muteAddress
    size = UInt32(MemoryLayout<UInt32>.size)
    if AudioObjectHasProperty(device, &muteAddr) {
        AudioObjectGetPropertyData(device, &muteAddr, 0, nil, &size, &muted)
    }
    return (UInt8((volume * 100).rounded()), muted != 0)
}

// MARK: - Keyboard (raw HID)

var keyboards: [IOHIDDevice] = []

func send(midi: Bool, to device: IOHIDDevice) {
    var report = [UInt8](repeating: 0, count: 32)
    report[0] = 0x0B
    report[1] = UInt8(ascii: "E")
    report[2] = UInt8(ascii: "N")
    report[3] = UInt8(ascii: "C")
    report[4] = midi ? 1 : 0
    let status = IOHIDDeviceSetReport(device, kIOHIDReportTypeOutput, 0, report, report.count)
    if status != kIOReturnSuccess {
        log("send failed: 0x\(String(status, radix: 16))")
    }
}

func sendVolume() {
    guard let device = defaultOutputDevice(), let (pct, muted) = volumeState(device) else { return }
    var report = [UInt8](repeating: 0, count: 32)
    report[0] = 0x0B
    report[1] = UInt8(ascii: "L")
    report[2] = UInt8(ascii: "V")
    report[3] = UInt8(ascii: "L")
    report[4] = pct
    report[5] = muted ? 1 : 0
    for keyboard in keyboards {
        IOHIDDeviceSetReport(keyboard, kIOHIDReportTypeOutput, 0, report, report.count)
    }
}

func sendTime(to targets: [IOHIDDevice] = keyboards) {
    let now = Calendar.current.dateComponents([.year, .month, .day, .weekday, .hour, .minute, .second], from: Date())
    guard let year = now.year, let month = now.month, let day = now.day, let weekday = now.weekday,
          let hour = now.hour, let minute = now.minute, let second = now.second else { return }
    var report = [UInt8](repeating: 0, count: 32)
    report[0] = 0x0B
    report[1] = UInt8(ascii: "T")
    report[2] = UInt8(ascii: "I")
    report[3] = UInt8(ascii: "M")
    report[4] = UInt8(year - 1980)
    report[5] = UInt8(month)
    report[6] = UInt8(day)
    report[7] = UInt8(weekday == 1 ? 7 : weekday - 1) // Foundation: Sunday = 1; RTC: Monday = 1
    report[8] = UInt8(hour)
    report[9] = UInt8(minute)
    report[10] = UInt8(second)
    for keyboard in targets {
        IOHIDDeviceSetReport(keyboard, kIOHIDReportTypeOutput, 0, report, report.count)
    }
}

func sync(_ reason: String) {
    let (midi, name) = wantMidi()
    log("\(reason): output \"\(name)\" -> \(midi ? "MID" : "VOL") (\(keyboards.count) keyboard(s))")
    keyboards.forEach { send(midi: midi, to: $0) }
}

let manager = IOHIDManagerCreate(kCFAllocatorDefault, IOOptionBits(kIOHIDOptionsTypeNone))
IOHIDManagerSetDeviceMatching(manager, [
    kIOHIDVendorIDKey: keyboardVID,
    kIOHIDProductIDKey: keyboardPID,
    kIOHIDPrimaryUsagePageKey: rawUsagePage,
    kIOHIDPrimaryUsageKey: rawUsage,
] as CFDictionary)

IOHIDManagerRegisterDeviceMatchingCallback(manager, { _, _, _, device in
    keyboards.append(device)
    // Give the firmware a moment to finish booting before talking to it.
    DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) {
        let (midi, name) = wantMidi()
        log("keyboard connected: output \"\(name)\" -> \(midi ? "MID" : "VOL")")
        send(midi: midi, to: device)
        sendTime(to: [device])
    }
}, nil)

IOHIDManagerRegisterDeviceRemovalCallback(manager, { _, _, _, device in
    keyboards.removeAll { $0 === device }
    log("keyboard disconnected")
}, nil)

IOHIDManagerScheduleWithRunLoop(manager, CFRunLoopGetMain(), CFRunLoopMode.defaultMode.rawValue)
let openStatus = IOHIDManagerOpen(manager, IOOptionBits(kIOHIDOptionsTypeNone))
if openStatus != kIOReturnSuccess {
    log("could not open HID manager: 0x\(String(openStatus, radix: 16))")
}

// MARK: - Watch the default output device

var outputAddress = AudioObjectPropertyAddress(
    mSelector: kAudioHardwarePropertyDefaultOutputDevice,
    mScope: kAudioObjectPropertyScopeGlobal,
    mElement: kAudioObjectPropertyElementMain)
// Volume/mute listeners follow the current output device.
var watchedDevice: AudioObjectID?
let volumeListener: AudioObjectPropertyListenerBlock = { _, _ in sendVolume() }

func watchVolume() {
    if let old = watchedDevice {
        var v = volumeAddress, m = muteAddress
        AudioObjectRemovePropertyListenerBlock(old, &v, DispatchQueue.main, volumeListener)
        AudioObjectRemovePropertyListenerBlock(old, &m, DispatchQueue.main, volumeListener)
    }
    watchedDevice = defaultOutputDevice()
    if let device = watchedDevice {
        var v = volumeAddress, m = muteAddress
        AudioObjectAddPropertyListenerBlock(device, &v, DispatchQueue.main, volumeListener)
        AudioObjectAddPropertyListenerBlock(device, &m, DispatchQueue.main, volumeListener)
    }
}

AudioObjectAddPropertyListenerBlock(AudioObjectID(kAudioObjectSystemObject), &outputAddress, DispatchQueue.main) { _, _ in
    watchVolume()
    sync("output changed")
}
watchVolume()

// Keep the keyboard clock in sync: hourly, and on clock / time zone changes.
Timer.scheduledTimer(withTimeInterval: 3600, repeats: true) { _ in sendTime() }
for name in [Notification.Name.NSSystemClockDidChange, .NSSystemTimeZoneDidChange] {
    NotificationCenter.default.addObserver(forName: name, object: nil, queue: .main) { _ in
        log("clock changed: resending time")
        sendTime()
    }
}

log("encoder-sync running")
CFRunLoopRun()

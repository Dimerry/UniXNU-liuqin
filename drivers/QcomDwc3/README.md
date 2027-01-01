# QcomDwc3

USB device and host mode for Qualcomm DWC3 controllers behind Apple's own stacks on iPadOS 27 (24A446).

`QcomDwc3Xdci` derives from the system's `AppleUSBXDCI` and `QcomDwc3Xhci` from `AppleUSBXHCI`. Each supplies what an Apple SoC subclass supplies: the register window, the interrupt, power and the PHYs. `IOUSBDeviceFamily`, `AppleUSBDeviceMux`, `IOUSBHostFamily`, configd's `USBDeviceConfiguration` plug-in and `lockdownd` run unchanged.

## Hardware

SM8550 with a PM8550B eUSB2 repeater, a QMP USB3/DP PHY and a PS5169 retimer. Sequences follow mainline Linux (`dwc3-qcom.c`, `phy-snps-eusb2.c`, `phy-qcom-eusb2-repeater.c`, `phy-qcom-qmp-combo.c`, `ps5169.c`). `QcomEusb2Phy.h`, `QcomQmpUsb3.h` and `LiuqinQmpUsb3.h` are GPL-2.0-only (`LICENSE`); the rest is BSD-2-Clause-Patent (`LICENSES/BSD-2-Clause-Patent.txt`).

## Roles

UCSI reports the cable partner: a host selects device mode and a peripheral selects host mode. Until UCSI answers, the charger's online value stands in for a host. One role runs at a time, with a core soft reset between roles.

In host mode the device stack asks for no power. The xHCI subclass keeps the controller on while its ports are idle.

With `usb=4` the device role is the board's own log port (`package/UsbLog.c`) in place of Apple's device stack. `qcom_dwc3_publish_beside()` adds the host role to it: a peripheral on the cable pauses the log port after one second, and the port has the controller again as soon as the peripheral is gone. `PortRole.h` holds the rules. The role follows UCSI's partner type; a partner that gives power and names neither USB nor an alternate mode is a charger and gets no role. No role swap is sent for a dock. After a host start that failed there is no other until the peripheral was unplugged.

### USB 3 in the host role (SM8475)

`LiuqinQmpUsb3.h` has the PHY's table; this tablet has no retimer. The DisplayPort notification of the PMIC firmware says which way the plug is in and whether a display has the cable's fast pairs (`qcom_usb_fast_pairs()`). USB 3 runs with nothing else on them or beside a display on two; a display on four leaves USB 2. The notification comes only for a partner with an alternate mode. For any other the role tries the plug one way and then the other before Apple's driver starts: it runs the controller on an event ring of its own, resets the USB 2 port once, and keeps the way in which the SuperSpeed port links (`partnerLinks()`). Neither way: USB 2. The pairs are settled before the host role starts. When a display takes them later, the role starts again as USB 2; the other way only within five seconds of the start, so a disk in use is not taken off the port. `QcomFastPairs` in `PortRole.h` holds the rules, and the two halves of the PHY share one reset under `gQmpLock`. The device role is USB 2.

## Event rings

The controller has one interrupt line, that of interrupter 0. Apple's driver uses interrupter 1 and up for transfers and 2 for isochronous ones, so `QcomDwc3Xhci` looks at their rings with a timer on the controller's work loop: every 100 us for 20 ms after a doorbell or an event, otherwise every 4 ms. The method is that of UniXNU/QcomDwc3 6e01157 (huanmeng), as are the core's settings for the host role; the fallback drivers for keyboards and mice are those of yzddmr6/onepluspad-2pro-macos (Leo Zhang).

## Interfaces

- `qcom_dwc3_bring_up()`, `qcom_dwc3_publish()`: called by the board's USB probe.
- `qcom_dwc3_vbus(int)`: the charger's online value.
- `qcom_ucsi_start()`, `qcom_ucsi_receive()`, `qcom_ucsi_tick()`, `qcom_ucsi_polling()`: UCSI over the charger's GLINK channel.
- Boot argument `usb`: 1 runs the driver, 2 adds register sampling, 3 also takes the controller off the bus and back once.
- Boot arguments `usb-host=<s>` and `usb-back=<s>`: force host mode after a delay, then return to the cable's role.
- `qcom_dwc3_publish_beside()`: the host role beside the board's log port (`usb=4`); boot argument `usb-host-role=0` leaves it out, `usb-host-quirks=<mask>` leaves out core settings (1, 2, 4; 7 without the argument).
- Boot argument `usb3`: 0 keeps the host role at USB 2, 1 (without the argument) gives USB 3 at 5 Gbps, 2 whatever both ends can.
- `kern.unixnu_usb_diag`: USB 3's state (`usb3:`), the port's role, the connector's status, the host controller's registers and the devices it enumerated.
- `native_usb_stats`: the `[usb]` rows of the boot log (`log-sys=1`).

## Coherence

`AppleUSBXDCI` does no cache maintenance. Stream 0x40 uses its own stage 1 SMMU context with an identity map of DRAM in write-back inner shareable 1 GiB blocks. The shared bypass bank leaves this master non-coherent.

## State

| State | Features |
| --- | --- |
| Working | Enumeration as `05ac:12ab` at 10 Gbps on a USB 3 cable and 480 Mbps on a USB 2 cable, re-enumeration, Trust dialog, pairing with a Mac, lockdown sessions and service start |
| Partial | Host mode: Apple's xHCI stack runs and completes commands on the Pad 6S Pro; on liuqin a dock with a disk, a mouse and a keyboard works, at USB 2 since 0.4.10 and with USB 3 since 0.5.26 (a disk at 5 Gbps beside a display on two pairs; a 2.4G receiver at full speed with the USB 3 half running) |
| Not tested | The other way round of the plug with USB 3 in the host role, a display on all four pairs beside USB 3, sustained transfers, app installation, the reverse cable orientation on USB 3 |

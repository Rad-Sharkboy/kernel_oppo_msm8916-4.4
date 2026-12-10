# Oppo A37 4.4 Kernel Changelog

## A37 boot image layout (2026-12-10)

- **Boot packaging:** Load the clean V2.5 ramdisk at 0x82000000, beyond the 4.4 Image's full memory range and below the splash carveout.
- **Recovery logs:** Supply the matching ramoops geometry in the boot command line in addition to the board device tree. The logs recovered after 03 were from TWRP's own kernel.

## A37 boot troubleshooting (2026-12-10)

### Boot and USB

- **Recovery logs:** Match TWRP's persistent console and message layout so recovery can read failed Android boots.
- **USB:** Keep soft disconnect separate from cable state, avoid calling back into the USB gadget core from pull-up, and restore normal PHY signaling before enumeration.

### Kernel cleanup

- **Test drivers:** Remove the USB compliance fixture and SMP2P self-test from the A37 build.

Bring-up 02 reached the boot animation and recorded two Android system server watchdog reports. The cause of the main-thread stall still needs a trace from the next boot.

## A37 LineageOS 17.1 bring-up (2026-12-10)

### Display and CPU

- **Screen wake:** Preserve the display controller's original settings after panel commands and restore the controller after a timeout. Fix command DMA cleanup and ignore invalid panel replies.
- **CPU:** Update the shared CPU policy once per touch boost. Serialize the input interval and check the frequency table before starting the interactive governor.

### Camera and Sensors

- **Camera:** Accept the 32-bit probe and sensor controls used by the V2.5 ROM. Avoid allocating memory for small camera bus transfers and preserve bus errors. Keep the bus powered while another camera client is using it.
- **Flash and torch:** Connect the LM3642 over the A37 camera bus, with the legacy call and flashlight interfaces. Honor the board current limit and stop a flash pulse after at most 500 ms.
- **Sensors:** Carry over the proximity IRQ and power fixes and the accelerometer FIFO fixes. Keep touch suspend and resume logs quiet during normal operation.

### Wi-Fi, Modem and Charging

- **Wi-Fi:** Bring back the Pronto Wi-Fi driver for the existing firmware. Clear suspend filters during resume even if the resume message cannot be allocated. Use smaller wireless event allocations.
- **Modem:** Allocate read buffers to fit each incoming message. Report transport errors without taking an extra packet wake hold.
- **Charging:** Retain the V2.5 board voltage and current limits. Restart charger monitoring when an I²C supply prevents suspend. Report failures to register ADC threshold clients.

### Storage and Memory

- **Storage:** Avoid duplicate SDHCI regulator votes and release the initial load vote when setup fails.
- **Graphics memory:** Free retained ION pages when their pool is destroyed.

The ARM64 build supports the ROM's 32-bit components. Boot, screen wake, camera, Wi-Fi and battery behavior still need a phone check.

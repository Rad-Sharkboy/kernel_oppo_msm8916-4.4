# Oppo A37 4.4 Kernel Changelog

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

// How the board introduces itself to the PCs on port 1 and port 2.
// These are placeholders: change them for a firmware of your own.
//
// USB_VID / USB_PID_*: 0xCAFE is a development value that no company owns. A product that is
// sold needs its own vendor ID (usb.org) or product IDs from a vendor that sublicenses them.
// Never use another company's vendor ID. Section 9.3 of the circuit file finds the board by
// USB_VID:USB_PID_PORT1; if you change them, change the search there too, or the next firmware
// needs the B button.
#ifndef USB_IDENTITY_H
#define USB_IDENTITY_H

#define USB_VID 0xCAFE
#define USB_PID_PORT1 0x4D11
#define USB_PID_PORT2 0x4D12

#define USB_MANUFACTURER "Manufacturer"
#define USB_PRODUCT_PORT1 "Product"
#define USB_PRODUCT_PORT2 "Product"
#define USB_SERIAL_PORT_NAME "Serial" // name of the serial (COM) interface on port 1

#endif

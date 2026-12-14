// SPDX-License-Identifier: MIT
#pragma once

// SoundSinth: diagnostics the stack writes on Core1 and usb_host.cpp prints
// on Core0. Every word has one writer (Core1); the reader only loads.

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Enumeration: failed and retried hub port enumerations, step of the last
// failure (usbh.c); requests resent for a damaged answer (device descriptor,
// configuration header, full configuration).
extern volatile uint32_t soundsinth_enum_failed;
extern volatile uint32_t soundsinth_enum_retried;
extern volatile uint32_t soundsinth_enum_bad;
extern volatile uint8_t  soundsinth_enum_fail_stage;

// Step hidh_open stopped at (hid_host.c), copied into the unbound record.
enum {
  SOUNDSINTH_HID_OPEN_OK       = 0,
  SOUNDSINTH_HID_OPEN_SHORT    = 1, // descriptor shorter than declared
  SOUNDSINTH_HID_OPEN_NO_HID   = 2, // no HID descriptor
  SOUNDSINTH_HID_OPEN_NO_SLOT  = 3, // no free interface (CFG_TUH_HID)
  SOUNDSINTH_HID_OPEN_NOT_EP   = 4, // not an endpoint descriptor
  SOUNDSINTH_HID_OPEN_EP_OPEN  = 5, // endpoint not opened
  SOUNDSINTH_HID_OPEN_NOT_HID  = 0xFF
};
extern volatile uint8_t soundsinth_hid_open_fail;

// Last interface no class driver took. Cleared at the start of every
// configuration parse and by the reader. itf SOUNDSINTH_NO_INTERFACE - the
// parse found no interface descriptor at all, bytes[] from the configuration
// start.
enum { SOUNDSINTH_NO_INTERFACE = 0xFF };
typedef struct {
  uint8_t  addr; // 0 - empty
  uint8_t  itf;
  uint8_t  cls;
  uint8_t  sub;
  uint8_t  proto;
  uint8_t  hid_step; // SOUNDSINTH_HID_OPEN_*
  uint8_t  num_itf;  // bNumInterfaces
  uint8_t  copy_len; // bytes[] filled
  uint16_t total_len; // wTotalLength
  uint16_t got_len;   // bytes actually received for the configuration
  uint16_t offset;    // interface descriptor offset in the configuration
  uint8_t  bytes[64]; // configuration from the interface descriptor on
} soundsinth_unbound_t;
extern soundsinth_unbound_t soundsinth_unbound;

// Enumeration under way, Core1 only: address being enumerated (0xFF - none),
// its last stage and how long ago that stage started.
void soundsinth_enum_state(uint8_t *daddr, uint8_t *stage, uint32_t *since_ms);

// Last RX timeout: EPX dev_addr | ep_addr << 8 | transfer type << 16 |
// state << 24 at that moment (hcd_rp2040.c).
extern volatile uint32_t soundsinth_hcd_rx_last;

// hcd_rp2040.c: control transfers cut by the deadline, root port connections
// by speed and disconnections, RX timeouts (all and those the SIE retried),
// the last control request cut short (usbh.c): ctrl_cut_req = daddr << 24 |
// bmRequestType << 16 | bRequest << 8 | ep_addr of the stage, ctrl_cut_value
// = wValue | wIndex << 16.
extern volatile uint32_t soundsinth_hcd_ctrl_timeouts;
extern volatile uint32_t soundsinth_hcd_conn_low;
extern volatile uint32_t soundsinth_hcd_conn_full;
extern volatile uint32_t soundsinth_hcd_disconn;
extern volatile uint32_t soundsinth_hcd_rx_timeouts;
extern volatile uint32_t soundsinth_hcd_rx_timeouts_kept;
extern volatile uint32_t soundsinth_hcd_ctrl_cut_req;
extern volatile uint32_t soundsinth_hcd_ctrl_cut_value;

// HID: interrupt IN transfers that did not succeed or brought 0 bytes, and
// the last failed one; failed report descriptor requests, the last of them,
// and interfaces mounted without a descriptor after all tries; stalled
// interrupt IN endpoints cleared with CLEAR_FEATURE(ENDPOINT_HALT).
typedef struct {
  uint32_t xfer_failed;
  uint32_t xfer_empty;
  uint32_t halt_cleared;
  uint8_t  xfer_daddr;
  uint8_t  xfer_result;
  uint8_t  cfg_daddr;
  uint8_t  cfg_request;
  uint8_t  cfg_result;
  uint8_t  cfg_itf;
  uint16_t cfg_failed;
  uint16_t cfg_given_up;
  uint16_t desc_too_large; // length of the last report descriptor skipped as larger than the enumeration buffer
} soundsinth_hid_diag_t;
extern soundsinth_hid_diag_t soundsinth_hid_diag;

// Data sequence errors: the first SOUNDSINTH_DATA_SEQ_KEEP of them since
// boot, taken in the IRQ before the transfer is failed (hcd_rp2040.c).
// The entry is written before soundsinth_hcd_data_seq grows.
enum { SOUNDSINTH_DATA_SEQ_KEEP = 8 };
typedef struct {
  uint32_t ints;         // USB interrupt status of this pass (BUFF_STATUS handled before)
  uint32_t buf_status;   // what is left after the BUFF_STATUS pass
  uint32_t epx_buf_ctrl; // EPX buffer control
  uint32_t addr_ctrl;    // dev_addr_ctrl
  uint32_t epx;          // dev_addr | ep_addr << 8 | state << 16 | next_pid << 24 | should_handle << 25 | type << 26
  uint32_t len;          // xferred_len | remaining_len << 16
} soundsinth_data_seq_t;
extern volatile uint32_t     soundsinth_hcd_data_seq;
extern soundsinth_data_seq_t soundsinth_data_seq_log[SOUNDSINTH_DATA_SEQ_KEEP];

// First interrupt IN endpoint of the device (polled on EPX), Core1 only:
// [0] ep_addr | state << 8 | next_pid << 16 | bInterval << 24; [1] EPX
// buffer control while the endpoint is on EPX, else 0; [2] frame of its
// last poll | current frame << 16. False - no such endpoint.
bool soundsinth_hcd_int_in_state(uint8_t daddr, uint32_t out[3]);

// Low-speed device on the root port (no SOF): runs the driver SOF service by the
// millisecond timer. Core1, from the stack loop; does nothing otherwise.
void soundsinth_hcd_no_sof_tick(void);

#ifdef __cplusplus
}
#endif

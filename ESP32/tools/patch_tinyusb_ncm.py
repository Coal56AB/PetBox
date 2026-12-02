import pathlib
import sys

source = pathlib.Path(sys.argv[1])
output = pathlib.Path(sys.argv[2])
text = source.read_text(encoding="utf-8")

def replace(old, updated):
    global text
    if text.count(old) != 1:
        raise SystemExit(f"NTB overlay expected one upstream fragment: {old}")
    text = text.replace(old, updated, 1)

replace("  recv_ntb_t *recv_tinyusb_ntb;",
        """  uint16_t recv_tinyusb_used;                         // Байты первого USB-пакета.
  recv_ntb_t *recv_tinyusb_ntb;""")
replace("  bool r = usbd_edpt_xfer(rhport, ncm_interface.ep_out, ncm_interface.recv_tinyusb_ntb->data, CFG_TUD_NCM_OUT_NTB_MAX_SIZE, false);",
        """  ncm_interface.recv_tinyusb_used = 0;
  const uint16_t first = tu_min16(ncm_interface.ep_size, CFG_TUD_NCM_OUT_NTB_MAX_SIZE);
  bool r = usbd_edpt_xfer(rhport, ncm_interface.ep_out, ncm_interface.recv_tinyusb_ntb->data, first, false);""")
replace("  if (ndp16->wLength < sizeof(ndp16_t) + 2 * sizeof(ndp16_datagram_t)) {",
        """  if (ndp16->wLength < sizeof(ndp16_t) + 2 * sizeof(ndp16_datagram_t) ||
      ndp16->wLength > len - nth16->wNdpIndex ||
      (ndp16->wLength - sizeof(ndp16_t)) % sizeof(ndp16_datagram_t) != 0) {""")
start = text.index("    // new NTB received\n")
end = text.index("  } else if (ep_addr == ncm_interface.ep_in)", start)
text = text[:start] + """    recv_ntb_t *ntb = ncm_interface.recv_tinyusb_ntb;
    if (ntb == NULL) {
      return true;
    }
    const uint16_t previous = ncm_interface.recv_tinyusb_used;
    bool valid = result == XFER_RESULT_SUCCESS && xferred_bytes <= CFG_TUD_NCM_OUT_NTB_MAX_SIZE - previous;
    const uint32_t received = valid ? previous + xferred_bytes : 0;
    const bool header_present = received >= sizeof(nth16_t);
    const uint16_t declared = header_present ? ntb->nth.wBlockLength : 0;

    // После завершенного блока кратной длины возможен пустой USB-пакет.
    if (valid && !previous && !xferred_bytes) {
      recv_put_ntb_into_free_list(ntb);
      ncm_interface.recv_tinyusb_ntb = NULL;
      tud_network_recv_renew_r(rhport);
      return true;
    }

    // Первый полный USB-пакет содержит заголовок NTH16.
    // Известная длина завершает прием на границе пакета без пустого пакета.
    uint16_t target = CFG_TUD_NCM_OUT_NTB_MAX_SIZE;
    if (header_present && ntb->nth.dwSignature == NTH16_SIGNATURE &&
        ntb->nth.wHeaderLength == sizeof(nth16_t) && declared && declared <= target) {
      target = declared;
    }
    if (valid && previous == 0 && xferred_bytes == ncm_interface.ep_size && target > received) {
      ncm_interface.recv_tinyusb_used = (uint16_t)received;
      const uint16_t remaining = (uint16_t)(target - received);
      const uint16_t packet_size = ncm_interface.ep_size;
      const uint16_t rounded = (uint16_t)(tu_div_ceil(remaining, packet_size) * packet_size);
      const uint16_t request = tu_min16(rounded, CFG_TUD_NCM_OUT_NTB_MAX_SIZE - (uint16_t)received);
      if (usbd_edpt_xfer(rhport, ncm_interface.ep_out, ntb->data + received,
                         request, false)) {
        return true;
      }
      valid = false;
    }

    const uint32_t ntb_length = declared && declared <= received ? declared : received;
    valid = valid && ntb_length >= sizeof(nth16_t) &&
            (!declared || declared <= received) && recv_validate_datagram(ntb, ntb_length);
    if (valid) {
      recv_put_ntb_into_ready_list(ntb);
    } else {
      recv_put_ntb_into_free_list(ntb);
    }
    ncm_interface.recv_tinyusb_ntb = NULL;
    ncm_interface.recv_tinyusb_used = 0;
    tud_network_recv_renew_r(rhport);
""" + text[end:]

transformed = text.encode("utf-8")
output.parent.mkdir(parents=True, exist_ok=True)
if not output.is_file() or output.read_bytes() != transformed:
    output.write_bytes(transformed)

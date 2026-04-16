from tbhost.ble_provision import SERVICE_UUID, STATUS_UUID, ProvStatus


def test_uuids_match_firmware_layout():
    # node_a/main/net/ble_prov.cpp: base a9e9XXXX-1f3c-4b5e-9d2a-54422d50524f
    assert SERVICE_UUID == "a9e90000-1f3c-4b5e-9d2a-54422d50524f"
    assert STATUS_UUID == "a9e90004-1f3c-4b5e-9d2a-54422d50524f"


def test_status_decode():
    st = ProvStatus.decode(bytes([3, 3, 0, 0xC5, 192, 168, 1, 42]))
    assert st.prov_state == "connected"
    assert st.link_state == "DISCOVERING"
    assert st.rssi == -59
    assert st.ip == "192.168.1.42"

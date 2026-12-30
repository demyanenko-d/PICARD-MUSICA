# Кадры и каналы - те же файлы, что у платы.
set(BACKEND ${CMAKE_CURRENT_LIST_DIR}/../../backend)

idf_component_register(
    SRCS main.cpp usb_port.cpp bench.cpp at_channel.cpp ble.cpp ble_device.cpp hid_queue.cpp control.cpp socket_net.cpp wifi.cpp ../at/at_modem.cpp
         ${BACKEND}/net/bridge/frame.cpp ${BACKEND}/net/bridge/mux.cpp
    INCLUDE_DIRS . .. ${BACKEND}
    REQUIRES bt esp-tls esp_event esp_netif esp_wifi lwip nvs_flash esp_driver_usb_serial_jtag esp_hal_usb esp_hw_support esp_timer
)

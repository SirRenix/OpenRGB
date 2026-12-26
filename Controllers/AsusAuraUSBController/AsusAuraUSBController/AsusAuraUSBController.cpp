/*---------------------------------------------------------*\
| AsusAuraUSBController.cpp                                 |
|                                                           |
|   Driver for ASUS Aura USB device                         |
|                                                           |
|   Martin Hartl (inlart)                       25 Apr 2020 |
|                                                           |
|   This file is part of the OpenRGB project                |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include <chrono>
#include <cstring>
#include <thread>
#include "AsusAuraUSBController.h"
#include "LogManager.h"
#include "StringUtils.h"

AuraUSBController::AuraUSBController(hid_device* dev_handle, const char* path, std::string dev_name)
{
    dev             = dev_handle;
    location        = path;
    name            = dev_name;
    connection_lost = false;
    reconnecting    = false;

    GetFirmwareVersion();
    GetConfigTable();
}

AuraUSBController::~AuraUSBController()
{
    if(dev != nullptr)
    {
        hid_close(dev);
    }
}

int AuraUSBController::WriteReport(const unsigned char* data, size_t size)
{
    int ret = -1;

    if(dev != nullptr)
    {
        ret = hid_write(dev, data, size);
    }

    /*-----------------------------------------------------*\
    | Writes done while restoring the device state must not |
    | start another reconnect                               |
    \*-----------------------------------------------------*/
    if((ret >= 0) || reconnecting)
    {
        return(ret);
    }

    /*-----------------------------------------------------*\
    | The handle can become invalid, for example after the  |
    | system resumed from sleep.  Reopen the device.  Give  |
    | it some time to come back on the first failure, after |
    | that only try once per write.                         |
    \*-----------------------------------------------------*/
    unsigned int attempts = connection_lost ? 1 : AURA_RECONNECT_ATTEMPTS;

    if(!connection_lost)
    {
        LOG_WARNING("[%s] Write failed, reopening device", name.c_str());
    }

    for(unsigned int attempt = 0; attempt < attempts; attempt++)
    {
        if(attempt > 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(AURA_RECONNECT_DELAY_MS));
        }

        if(dev != nullptr)
        {
            hid_close(dev);
        }

        dev = hid_open_path(location.c_str());

        if(dev == nullptr)
        {
            continue;
        }

        reconnecting = true;
        OnReconnect();
        reconnecting = false;

        ret = hid_write(dev, data, size);

        if(ret >= 0)
        {
            LOG_INFO("[%s] Device reopened", name.c_str());

            connection_lost = false;
            return(ret);
        }
    }

    if(!connection_lost)
    {
        LOG_ERROR("[%s] Device could not be reopened", name.c_str());
    }

    connection_lost = true;

    return(-1);
}

void AuraUSBController::OnReconnect()
{
}

unsigned int AuraUSBController::GetChannelCount()
{
    return((unsigned int)device_info.size());
}

std::string AuraUSBController::GetDeviceLocation()
{
    return("HID: " + location);
}

std::string AuraUSBController::GetDeviceName()
{
    return(name);
}

std::string AuraUSBController::GetSerialString()
{
    wchar_t serial_string[128];
    int ret = hid_get_serial_number_string(dev, serial_string, 128);

    if(ret != 0)
    {
        return("");
    }

    return(StringUtils::wstring_to_string(serial_string));
}

std::string AuraUSBController::GetDeviceVersion()
{
    return(std::string(version));
}

const std::vector<AuraDeviceInfo>& AuraUSBController::GetAuraDevices() const
{
    return(device_info);
}

void AuraUSBController::GetConfigTable()
{
    unsigned char usb_buf[65];

    /*-----------------------------------------------------*\
    | Zero out buffer                                       |
    \*-----------------------------------------------------*/
    memset(usb_buf, 0x00, sizeof(usb_buf));

    /*-----------------------------------------------------*\
    | Set up config table request packet                    |
    \*-----------------------------------------------------*/
    usb_buf[0x00]   = 0xEC;
    usb_buf[0x01]   = AURA_REQUEST_CONFIG_TABLE;

    /*-----------------------------------------------------*\
    | Send packet                                           |
    \*-----------------------------------------------------*/
    hid_write(dev, usb_buf, 65);
    hid_read(dev, usb_buf, 65);

    /*-----------------------------------------------------*\
    | Copy the firmware string if the reply ID is correct   |
    \*-----------------------------------------------------*/
    if(usb_buf[1] == 0x30)
    {
        memcpy(config_table, &usb_buf[4], 60);

        LOG_DEBUG("[%s] ASUS Aura USB config table:", version);

        for(int i = 0; i < 60; i+=6)
        {
            LOG_DEBUG("[%s] %02X %02X %02X %02X %02X %02X", version,
                                                            config_table[i + 0],
                                                            config_table[i + 1],
                                                            config_table[i + 2],
                                                            config_table[i + 3],
                                                            config_table[i + 4],
                                                            config_table[i + 5]);
        }
    }
    else
    {
        LOG_INFO("[%s] Could not read config table, can not add device", version);
        delete this;
    }
}

void AuraUSBController::GetFirmwareVersion()
{
    unsigned char usb_buf[65];

    /*-----------------------------------------------------*\
    | Zero out buffer                                       |
    \*-----------------------------------------------------*/
    memset(usb_buf, 0x00, sizeof(usb_buf));

    /*-----------------------------------------------------*\
    | Set up firmware version request packet                |
    \*-----------------------------------------------------*/
    usb_buf[0x00]   = 0xEC;
    usb_buf[0x01]   = AURA_REQUEST_FIRMWARE_VERSION;

    /*-----------------------------------------------------*\
    | Send packet                                           |
    \*-----------------------------------------------------*/
    hid_write(dev, usb_buf, 65);
    hid_read(dev, usb_buf, 65);

    /*-----------------------------------------------------*\
    | Copy the firmware string if the reply ID is correct   |
    \*-----------------------------------------------------*/
    if(usb_buf[1] == 0x02)
    {
        memcpy(version, &usb_buf[2], 16);
    }
}

void AuraUSBController::SendDirect
    (
    unsigned char   device,
    unsigned short  led_count,
    RGBColor*  colors
    )
{
    unsigned char usb_buf[65];
    unsigned char command           =      device;
    unsigned char leds_offset       =      0x00;
    unsigned char leds_in_packet    =      LEDS_PER_PACKET;
    unsigned short leds_configured  =      0;

    while(leds_configured < led_count)
    {
        if(leds_configured + leds_in_packet < led_count)
        {
            leds_configured += leds_in_packet;
        }
        else
        {
            command |= AURA_DIRECT_CMD_APPLY;
            leds_in_packet = led_count - leds_configured;
            leds_configured = led_count;
        }

        /*-----------------------------------------------------*\
        | Zero out buffer                                       |
        \*-----------------------------------------------------*/
        memset(usb_buf, 0x00, sizeof(usb_buf));

        /*-----------------------------------------------------*\
        | Set up message packet                                 |
        \*-----------------------------------------------------*/
        usb_buf[0x00]   = 0xEC;
        usb_buf[0x01]   = AURA_CONTROL_MODE_DIRECT;
        usb_buf[0x02]   = command;
        usb_buf[0x03]   = leds_offset;
        usb_buf[0x04]   = leds_in_packet;

        /*-----------------------------------------------------*\
        | Copy in color data bytes                              |
        \*-----------------------------------------------------*/
        for(unsigned char led_idx = 0; led_idx < leds_in_packet; led_idx++)
        {

            usb_buf[0x05 + (led_idx * 3)] = RGBGetRValue(colors[leds_configured - leds_in_packet + led_idx]);
            usb_buf[0x06 + (led_idx * 3)] = RGBGetGValue(colors[leds_configured - leds_in_packet + led_idx]);
            usb_buf[0x07 + (led_idx * 3)] = RGBGetBValue(colors[leds_configured - leds_in_packet + led_idx]);
        }

        /*-----------------------------------------------------*\
        | Send packet                                           |
        \*-----------------------------------------------------*/
        WriteReport(usb_buf, 65);

        leds_offset += leds_in_packet;

        if(leds_configured > 255)
        {
            command |= AURA_DIRECT_CMD_8BIT_OVERFLOW;
            leds_offset = leds_configured - 256;
        }
    }
}

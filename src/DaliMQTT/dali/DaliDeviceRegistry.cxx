// Copyright (c) 2026 Alice-Trade Inc.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dali/DaliDeviceRegistry.hxx"
#include "dali/DaliDT8OpCodes.hxx"
#include "utils/NvsHandle.hxx"
#include <algorithm>
#include <cstring>
#include <esp_log.h>
#include <esp_timer.h>

namespace daliMQTT {

static constexpr char TAG[] = "DaliRegistry";
static constexpr char NVS_MAP_KEY[] = "addr_map";

DaliDeviceRegistry::DaliDeviceRegistry(DaliBusEngine& busEngine) : m_bus(busEngine) {
    m_internalToLongMap.fill(InvalidLongAddr);
}

DaliDeviceRegistry::~DaliDeviceRegistry() {
    m_bus.setSnifferCallback(nullptr, nullptr);
    if (m_pollTaskHandle)
        vTaskDelete(m_pollTaskHandle);
}

esp_err_t DaliDeviceRegistry::init() {
    ESP_LOGI(TAG, "Initializing DALI Device Registry...");

    m_bus.setSnifferCallback(snifferCallbackEntry, this);

    if (!loadAddressMapFromNvs()) {
        ESP_LOGI(TAG, "Address map not found in NVS. Full scan will be performed.");
    }

    return ESP_OK;
}

void DaliDeviceRegistry::start() {
    if (!m_pollTaskHandle) {
        m_pollTaskHandle =
            xTaskCreateStatic(pollTaskRunner, "dali_poll_task", POLL_TASK_STACK_SIZE, this,
                              CONFIG_DALI2MQTT_DALI_POLL_TASK_PRIORITY, m_pollTaskStack, &m_pollTaskBuffer);
    }
}

void DaliDeviceRegistry::snifferCallbackEntry(const DaliRawFrame& frame, uint8_t, void* ctx) {
    auto* self = static_cast<DaliDeviceRegistry*>(ctx);
    if (frame.bits == 16) {
        self->processSnifferFrame(frame);
    } else if (frame.bits == 24) {
        self->processInputDeviceFrame(frame);
    }
}

void DaliDeviceRegistry::notifyDeviceChange(const ControlGear& gear) const {
    if (!m_deviceStateCb)
        return;

    DeviceStateChangeEvent ev{.longAddress = gear.longAddress,
                              .internalAddress = gear.internalAddress,
                              .level = gear.currentLevel,
                              .statusByte = gear.statusByte,
                              .available = gear.available};
    if (gear.color.has_value()) {
        ev.colorTemp = gear.color->currentTc;
        ev.rgb = gear.color->currentRgb;
        ev.colorMode = gear.color->activeMode;
    }
    m_deviceStateCb(ev, m_deviceStateCtx);
}

void DaliDeviceRegistry::notifyAffectedDevices(const DeviceMask& affectedMask) const {
    if (!m_deviceStateCb || affectedMask.none())
        return;

    for (size_t i = 0; i < MaxTotalDevices; ++i) {
        if (!affectedMask.test(i))
            continue;

        ControlGear copyGear;
        bool found = false;
        {
            std::lock_guard<std::mutex> lock(m_registryMutex);
            if (i < m_devices.size()) {
                if (const auto* gear = etl::get_if<ControlGear>(&m_devices[i])) {
                    copyGear = *gear;
                    found = true;
                }
            }
        }
        if (found) {
            notifyDeviceChange(copyGear);
        }
    }
}

void DaliDeviceRegistry::notifyGroupChange(const uint8_t busId, const uint8_t groupId,
                                           const DaliGroupState& state) const {
    if (!m_groupStateCb)
        return;

    const GroupStateChangeEvent ev{.busId = busId,
                                   .groupId = groupId,
                                   .level = state.currentLevel,
                                   .colorTemp = state.colorTemp,
                                   .rgb = state.rgb,
                                   .colorMode = state.colorMode};
    m_groupStateCb(ev, m_groupStateCtx);
}

void DaliDeviceRegistry::notifyInputEvent(const InputDeviceEvent& ev) const {
    if (m_inputEventCb) {
        m_inputEventCb(ev, m_inputEventCtx);
    }
}

void DaliDeviceRegistry::processSnifferFrame(const DaliRawFrame& frame) {
    std::lock_guard<std::mutex> snifferLock(m_snifferMutex);

    const uint8_t addrByte = static_cast<uint8_t>((frame.data >> 8) & 0xFF);
    const uint8_t dataByte = static_cast<uint8_t>(frame.data & 0xFF);

    if ((addrByte & 0xE0) == 0xA0 || (addrByte & 0xE0) == 0xC0)
        return;

    const bool isCommand = (addrByte & 0x01) == 0x01;
    const bool isBroadcast = (addrByte == 0xFE || addrByte == 0xFF);
    const uint8_t busId = m_bus.getBusId();

    std::optional<uint8_t> targetGroup;
    std::optional<uint8_t> targetShort;

    if (!isBroadcast) {
        if ((addrByte & 0xE0) == 0x80)
            targetGroup = (addrByte >> 1) & 0x0F;
        else if ((addrByte & 0x80) == 0x00)
            targetShort = (addrByte >> 1) & 0x3F;
    }

    if (targetGroup.has_value()) {
        const uint8_t gid = *targetGroup;
        DaliGroupState updatedState;
        bool shouldNotifyGroup = true;
        {
            std::lock_guard<std::mutex> lock(m_registryMutex);
            auto& gState = m_groupStates[busId][gid];
            if (!isCommand) {
                if (dataByte == 255) {
                    shouldNotifyGroup = false;
                } else {
                    gState.currentLevel = dataByte;
                    if (dataByte > 0)
                        gState.lastLevel = dataByte;
                }
            } else {
                const auto op = static_cast<OpCode>(dataByte);
                constexpr uint8_t STEP_SIZE = 10;

                switch (op) {
                case OpCode::Off:
                    gState.currentLevel = 0;
                    break;

                case OpCode::StepDownAndOff:
                    if (gState.currentLevel <= 1) {
                        gState.currentLevel = 0;
                    } else {
                        gState.currentLevel = static_cast<uint8_t>(gState.currentLevel - 1);
                        gState.lastLevel = gState.currentLevel;
                    }
                    break;

                case OpCode::RecallMaxLevel:
                    gState.currentLevel = 254;
                    break;

                case OpCode::RecallMinLevel:
                    gState.currentLevel = 1;
                    break;

                case OpCode::OnAndStepUp:
                    if (gState.currentLevel == 0) {
                        gState.currentLevel = 1;
                    } else {
                        gState.currentLevel = static_cast<uint8_t>(std::min<int>(254, gState.currentLevel + 1));
                    }
                    gState.lastLevel = gState.currentLevel;
                    break;

                case OpCode::Up:
                case OpCode::StepUp:
                    if (gState.currentLevel > 0) {
                        gState.currentLevel = static_cast<uint8_t>(std::min(254, gState.currentLevel + STEP_SIZE));
                        gState.lastLevel = gState.currentLevel;
                    }
                    break;

                case OpCode::Down:
                case OpCode::StepDown:
                    if (gState.currentLevel > STEP_SIZE) {
                        gState.currentLevel -= STEP_SIZE;
                    } else if (gState.currentLevel > 0) {
                        gState.currentLevel = 1;
                    }
                    gState.lastLevel = gState.currentLevel;
                    break;

                default:
                    break;
                }
            }
            updatedState = gState;
        }
        if (shouldNotifyGroup) {
            notifyGroupChange(busId, gid, updatedState);
        }
    }

    {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        m_snifferEventsScratchpad.clear();

        for (auto& dev : m_devices) {
            auto* gear = etl::get_if<ControlGear>(&dev);
            if (!gear || gear->internalAddress.bus() != busId)
                continue;

            bool affected = isBroadcast;
            if (!affected && targetShort.has_value()) {
                if (gear->internalAddress.shortAddr() == *targetShort)
                    affected = true;
            }
            if (!affected && targetGroup.has_value()) {
                auto it = m_groupAssignments.find(gear->longAddress);
                if (it != m_groupAssignments.end() && it->second.test(*targetGroup))
                    affected = true;
            }

            if (!affected)
                continue;

            bool notify = false;
            if (!isCommand) {
                if (dataByte == 255) {
                    requestSync(gear->internalAddress, 150);
                } else {
                    gear->currentLevel = dataByte;
                    if (dataByte > 0)
                        gear->lastLevel = dataByte;
                    notify = true;
                }
            } else {
                const auto op = static_cast<OpCode>(dataByte);
                if (op == OpCode::Off) {
                    gear->currentLevel = 0;
                    notify = true;
                } else if (op == OpCode::StepDownAndOff) {
                    if (gear->currentLevel > 0) {
                        if (gear->currentLevel <= gear->minLevel) {
                            gear->currentLevel = 0;
                        } else {
                            gear->currentLevel = static_cast<uint8_t>(gear->currentLevel - 1);
                            gear->lastLevel = gear->currentLevel;
                        }
                        notify = true;
                    }
                    requestSync(gear->internalAddress, 300);
                } else if (op == OpCode::RecallMaxLevel) {
                    gear->currentLevel = gear->maxLevel;
                    if (gear->currentLevel > 0)
                        gear->lastLevel = gear->currentLevel;
                    notify = true;
                } else if (op == OpCode::RecallMinLevel) {
                    gear->currentLevel = gear->minLevel;
                    if (gear->currentLevel > 0)
                        gear->lastLevel = gear->currentLevel;
                    notify = true;
                } else if (op == OpCode::OnAndStepUp) {
                    if (gear->currentLevel == 0) {
                        gear->currentLevel = gear->minLevel;
                    } else if (gear->currentLevel < gear->maxLevel) {
                        gear->currentLevel = static_cast<uint8_t>(gear->currentLevel + 1);
                    }
                    if (gear->currentLevel > 0)
                        gear->lastLevel = gear->currentLevel;
                    notify = true;
                    requestSync(gear->internalAddress, 300);
                } else {
                    requestSync(gear->internalAddress, 300);
                }
            }

            if (notify && !m_snifferEventsScratchpad.full()) {
                DeviceStateChangeEvent ev{.longAddress = gear->longAddress,
                                          .internalAddress = gear->internalAddress,
                                          .level = gear->currentLevel,
                                          .statusByte = gear->statusByte,
                                          .available = gear->available};
                if (gear->color.has_value()) {
                    ev.colorTemp = gear->color->currentTc;
                    ev.rgb = gear->color->currentRgb;
                    ev.colorMode = gear->color->activeMode;
                }
                m_snifferEventsScratchpad.push_back(ev);
            }
        }
    }

    if (m_deviceStateCb) {
        for (const auto& ev : m_snifferEventsScratchpad) {
            m_deviceStateCb(ev, m_deviceStateCtx);
        }
    }
}

void DaliDeviceRegistry::processInputDeviceFrame(const DaliRawFrame& frame) const {
    const uint32_t raw = frame.data;
    if ((raw & (1UL << 16)) != 0) {
        return; // Command frame, not an event
    }

    InputDeviceEvent ev{};
    ev.busId = m_bus.getBusId();
    ev.eventCode = static_cast<uint16_t>(raw & 0x03FF);
    const bool bit23 = (raw & (1UL << 23)) != 0;
    const bool bit22 = (raw & (1UL << 22)) != 0;
    const bool bit15 = (raw & (1UL << 15)) != 0;
    const uint8_t instanceField = static_cast<uint8_t>((raw >> 10) & 0x1F);

    if (!bit23) {
        ev.addressType = InputAddressType::Short;
        ev.shortAddress = static_cast<uint8_t>((raw >> 17) & 0x3F);
        const auto longAddrOpt = getLongAddress(DaliInternalAddr(ev.busId, ev.shortAddress), true);
        if (longAddrOpt.has_value()) {
            ev.longAddress = *longAddrOpt;
        }
        if (!bit15) {
            ev.instanceType = instanceField;
            ev.instanceNumber = 0;
        } else {
            ev.instanceNumber = instanceField;
            ev.instanceType = 0;
        }
    } else {
        if (!bit22 && !bit15) {
            ev.addressType = InputAddressType::Group;
            ev.shortAddress = static_cast<uint8_t>((raw >> 17) & 0x1F);
            ev.instanceType = instanceField;
        } else if (!bit22 && bit15) {
            ev.addressType = InputAddressType::Instance;
            ev.instanceType = static_cast<uint8_t>((raw >> 17) & 0x1F);
            ev.instanceNumber = instanceField;
        } else if (bit22 && !bit15) {
            ev.addressType = InputAddressType::InstanceGroup;
            ev.shortAddress = static_cast<uint8_t>((raw >> 17) & 0x1F);
            ev.instanceType = instanceField;
        } else {
            return;
        }
    }

    notifyInputEvent(ev);
}

esp_err_t DaliDeviceRegistry::setBrightness(const DaliLongAddress_t longAddr, const uint8_t level) {
    const auto intAddrOpt = getInternalAddress(longAddr);
    if (!intAddrOpt)
        return ESP_ERR_NOT_FOUND;

    const uint8_t safeLevel = std::min<uint8_t>(level, 254);
    const esp_err_t err = m_bus.sendDAPC(DaliAddressType::Short, intAddrOpt->shortAddr(), safeLevel);
    if (err == ESP_OK) {
        ControlGear copyGear;
        bool found = false;
        {
            std::lock_guard<std::mutex> lock(m_registryMutex);
            for (auto& dev : m_devices) {
                if (auto* gear = etl::get_if<ControlGear>(&dev); gear && gear->longAddress == longAddr) {
                    gear->currentLevel = safeLevel;
                    if (safeLevel > 0)
                        gear->lastLevel = safeLevel;
                    copyGear = *gear;
                    found = true;
                    break;
                }
            }
        }
        if (found)
            notifyDeviceChange(copyGear);
    }
    return err;
}

esp_err_t DaliDeviceRegistry::setPower(const DaliLongAddress_t longAddr, const bool on) {
    const auto intAddrOpt = getInternalAddress(longAddr);
    if (!intAddrOpt)
        return ESP_ERR_NOT_FOUND;

    if (!on) {
        const esp_err_t err = m_bus.sendGearCommand(DaliAddressType::Short, intAddrOpt->shortAddr(), OpCode::Off);
        if (err == ESP_OK) {
            ControlGear copyGear;
            bool found = false;
            {
                std::lock_guard<std::mutex> lock(m_registryMutex);
                for (auto& dev : m_devices) {
                    if (auto* gear = etl::get_if<ControlGear>(&dev); gear && gear->longAddress == longAddr) {
                        gear->currentLevel = 0;
                        copyGear = *gear;
                        found = true;
                        break;
                    }
                }
            }
            if (found)
                notifyDeviceChange(copyGear);
        }
        return err;
    }

    uint8_t restoreLevel = 254;
    {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        for (const auto& dev : m_devices) {
            if (const auto* gear = etl::get_if<ControlGear>(&dev); gear && gear->longAddress == longAddr) {
                const uint8_t fallback = std::clamp<uint8_t>(gear->maxLevel, 1, 254);
                restoreLevel = (gear->lastLevel > 0 && gear->lastLevel <= 254) ? gear->lastLevel : fallback;
                break;
            }
        }
    }
    return setBrightness(longAddr, restoreLevel);
}

esp_err_t DaliDeviceRegistry::sendDt8ColorTemp(const DaliAddressType addrType, const uint8_t addr,
                                               const uint16_t mireds) const {
    DaliBusLock bus_lock(m_bus);

    esp_err_t err = m_bus.setDtr1(static_cast<uint8_t>((mireds >> 8) & 0xFF));
    if (err != ESP_OK)
        return err;

    err = m_bus.setDtr0(static_cast<uint8_t>(mireds & 0xFF));
    if (err != ESP_OK)
        return err;

    err = m_bus.sendGearSpecial(SpecialOpCode::EnableDeviceTypeX, 8);
    if (err != ESP_OK)
        return err;

    err = m_bus.sendGearCommand(addrType, addr, static_cast<OpCode>(DT8OpCode::SetTempTc));
    if (err != ESP_OK)
        return err;

    err = m_bus.sendGearSpecial(SpecialOpCode::EnableDeviceTypeX, 8);
    if (err != ESP_OK)
        return err;

    return m_bus.sendGearCommand(addrType, addr, static_cast<OpCode>(DT8OpCode::Activate));
}

esp_err_t DaliDeviceRegistry::sendDt8Color(const DaliAddressType addrType, const uint8_t addr, const uint8_t r,
                                           const uint8_t g, const uint8_t b, std::optional<uint8_t> w,
                                           std::optional<uint8_t> a, std::optional<uint8_t> f) const {
    DaliBusLock bus_lock(m_bus);

    esp_err_t err = m_bus.setDtr2(b);
    if (err != ESP_OK)
        return err;
    err = m_bus.setDtr1(g);
    if (err != ESP_OK)
        return err;
    err = m_bus.setDtr0(r);
    if (err != ESP_OK)
        return err;

    err = m_bus.sendGearSpecial(SpecialOpCode::EnableDeviceTypeX, 8);
    if (err != ESP_OK)
        return err;
    err = m_bus.sendGearCommand(addrType, addr, static_cast<OpCode>(DT8OpCode::SetTempRGB));
    if (err != ESP_OK)
        return err;

    if (w.has_value() || a.has_value() || f.has_value()) {
        err = m_bus.setDtr2(f.value_or(0xFF));
        if (err != ESP_OK)
            return err;
        err = m_bus.setDtr1(a.value_or(0xFF));
        if (err != ESP_OK)
            return err;
        err = m_bus.setDtr0(w.value_or(0xFF));
        if (err != ESP_OK)
            return err;

        err = m_bus.sendGearSpecial(SpecialOpCode::EnableDeviceTypeX, 8);
        if (err != ESP_OK)
            return err;
        err = m_bus.sendGearCommand(addrType, addr, static_cast<OpCode>(DT8OpCode::SetTempWAF));
        if (err != ESP_OK)
            return err;
    }

    err = m_bus.sendGearSpecial(SpecialOpCode::EnableDeviceTypeX, 8);
    if (err != ESP_OK)
        return err;
    return m_bus.sendGearCommand(addrType, addr, static_cast<OpCode>(DT8OpCode::Activate));
}

esp_err_t DaliDeviceRegistry::setColorTemp(const DaliLongAddress_t longAddr, const uint16_t mireds) {
    const auto intAddrOpt = getInternalAddress(longAddr);
    if (!intAddrOpt)
        return ESP_ERR_NOT_FOUND;

    const esp_err_t err = sendDt8ColorTemp(DaliAddressType::Short, intAddrOpt->shortAddr(), mireds);
    if (err != ESP_OK)
        return err;

    ControlGear copyGear;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        for (auto& dev : m_devices) {
            if (auto* gear = etl::get_if<ControlGear>(&dev); gear && gear->longAddress == longAddr) {
                if (!gear->color.has_value())
                    gear->color = ColorFeatures();
                gear->color->currentTc = mireds;
                gear->color->activeMode = DaliColorMode::Tc;
                copyGear = *gear;
                found = true;
                break;
            }
        }
    }
    if (found)
        notifyDeviceChange(copyGear);

    return ESP_OK;
}

esp_err_t DaliDeviceRegistry::setColor(const DaliLongAddress_t longAddr, const uint8_t r, const uint8_t g,
                                       const uint8_t b, std::optional<uint8_t> w, std::optional<uint8_t> a,
                                       std::optional<uint8_t> f) {
    const auto intAddrOpt = getInternalAddress(longAddr);
    if (!intAddrOpt)
        return ESP_ERR_NOT_FOUND;

    const esp_err_t err = sendDt8Color(DaliAddressType::Short, intAddrOpt->shortAddr(), r, g, b, w, a, f);
    if (err != ESP_OK)
        return err;

    ControlGear copyGear;
    bool found = false;
    {
        std::lock_guard lock(m_registryMutex);
        for (auto& dev : m_devices) {
            if (auto* gear = etl::get_if<ControlGear>(&dev); gear && gear->longAddress == longAddr) {
                if (!gear->color.has_value())
                    gear->color = ColorFeatures();
                gear->color->currentRgb = DaliRGB{r, g, b, w};
                gear->color->activeMode =
                    (gear->color->rgbChannels >= 4) || (gear->color->rgbChannels == 0 && w.has_value())
                        ? DaliColorMode::Rgbw
                        : DaliColorMode::Rgb;
                copyGear = *gear;
                found = true;
                break;
            }
        }
    }
    if (found)
        notifyDeviceChange(copyGear);

    return ESP_OK;
}

esp_err_t DaliDeviceRegistry::setGroupColorTemp(const uint8_t busId, const uint8_t groupId, const uint16_t mireds) {
    if (groupId >= 16 || busId >= BusCount)
        return ESP_ERR_INVALID_ARG;

    const esp_err_t err = sendDt8ColorTemp(DaliAddressType::Group, groupId, mireds);
    if (err != ESP_OK)
        return err;

    DaliGroupState updatedState;
    DeviceMask affectedMask;
    {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        m_groupStates[busId][groupId].colorTemp = mireds;
        m_groupStates[busId][groupId].colorMode = DaliColorMode::Tc;
        updatedState = m_groupStates[busId][groupId];

        for (size_t i = 0; i < m_devices.size(); ++i) {
            if (auto* gear = etl::get_if<ControlGear>(&m_devices[i])) {
                if (gear->internalAddress.bus() != busId)
                    continue;

                auto it = m_groupAssignments.find(gear->longAddress);
                if (it != m_groupAssignments.end() && it->second.test(groupId)) {
                    if (gear->color.has_value() && gear->color->supportsTc) {
                        gear->color->currentTc = mireds;
                        gear->color->activeMode = DaliColorMode::Tc;
                        affectedMask.set(i);
                    }
                }
            }
        }
    }

    notifyGroupChange(busId, groupId, updatedState);
    notifyAffectedDevices(affectedMask);
    return ESP_OK;
}

esp_err_t DaliDeviceRegistry::setGroupColor(const uint8_t busId, const uint8_t groupId, const uint8_t r,
                                            const uint8_t g, const uint8_t b, std::optional<uint8_t> w,
                                            std::optional<uint8_t> a, std::optional<uint8_t> f) {
    if (groupId >= 16 || busId >= BusCount)
        return ESP_ERR_INVALID_ARG;

    const esp_err_t err = sendDt8Color(DaliAddressType::Group, groupId, r, g, b, w, a, f);
    if (err != ESP_OK)
        return err;

    DaliGroupState updatedState;
    DeviceMask affectedMask;
    {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        bool groupHasRgbw = w.has_value();

        for (size_t i = 0; i < m_devices.size(); ++i) {
            if (auto* gear = etl::get_if<ControlGear>(&m_devices[i])) {
                if (gear->internalAddress.bus() != busId)
                    continue;

                auto it = m_groupAssignments.find(gear->longAddress);
                if (it != m_groupAssignments.end() && it->second.test(groupId)) {
                    if (gear->color.has_value() && gear->color->supportsRgb) {
                        const bool isRgbw = w.has_value() || gear->color->rgbChannels >= 4;
                        gear->color->currentRgb = DaliRGB{r, g, b, w};
                        gear->color->activeMode = isRgbw ? DaliColorMode::Rgbw : DaliColorMode::Rgb;
                        if (isRgbw)
                            groupHasRgbw = true;
                        affectedMask.set(i);
                    }
                }
            }
        }

        m_groupStates[busId][groupId].rgb = DaliRGB{r, g, b, w};
        m_groupStates[busId][groupId].colorMode = groupHasRgbw ? DaliColorMode::Rgbw : DaliColorMode::Rgb;
        updatedState = m_groupStates[busId][groupId];
    }

    notifyGroupChange(busId, groupId, updatedState);
    notifyAffectedDevices(affectedMask);
    return ESP_OK;
}

esp_err_t DaliDeviceRegistry::setGroupBrightness(const uint8_t busId, const uint8_t groupId, const uint8_t level) {
    if (groupId >= 16 || busId >= BusCount)
        return ESP_ERR_INVALID_ARG;
    const uint8_t safeLevel = std::min<uint8_t>(level, 254);
    const esp_err_t err = m_bus.sendDAPC(DaliAddressType::Group, groupId, safeLevel);
    if (err == ESP_OK) {
        DaliGroupState updatedState;
        DeviceMask affectedMask;

        {
            std::lock_guard<std::mutex> lock(m_registryMutex);
            m_groupStates[busId][groupId].currentLevel = safeLevel;
            if (safeLevel > 0)
                m_groupStates[busId][groupId].lastLevel = safeLevel;
            updatedState = m_groupStates[busId][groupId];

            for (size_t i = 0; i < m_devices.size(); ++i) {
                if (auto* gear = etl::get_if<ControlGear>(&m_devices[i])) {
                    if (gear->internalAddress.bus() != busId)
                        continue;

                    auto it = m_groupAssignments.find(gear->longAddress);
                    if (it != m_groupAssignments.end() && it->second.test(groupId)) {
                        gear->currentLevel = safeLevel;
                        if (safeLevel > 0)
                            gear->lastLevel = safeLevel;
                        affectedMask.set(i);
                    }
                }
            }
        }

        notifyGroupChange(busId, groupId, updatedState);
        notifyAffectedDevices(affectedMask);
    }
    return err;
}

esp_err_t DaliDeviceRegistry::setGroupPower(const uint8_t busId, const uint8_t groupId, const bool on) {
    if (groupId >= 16 || busId >= BusCount)
        return ESP_ERR_INVALID_ARG;
    if (!on) {
        const esp_err_t err = m_bus.sendGearCommand(DaliAddressType::Group, groupId, OpCode::Off);
        if (err == ESP_OK) {
            DaliGroupState updatedState;
            DeviceMask affectedMask;
            {
                std::lock_guard<std::mutex> lock(m_registryMutex);
                m_groupStates[busId][groupId].currentLevel = 0;
                updatedState = m_groupStates[busId][groupId];

                for (size_t i = 0; i < m_devices.size(); ++i) {
                    if (auto* gear = etl::get_if<ControlGear>(&m_devices[i])) {
                        if (gear->internalAddress.bus() != busId)
                            continue;

                        auto it = m_groupAssignments.find(gear->longAddress);
                        if (it != m_groupAssignments.end() && it->second.test(groupId)) {
                            gear->currentLevel = 0;
                            affectedMask.set(i);
                        }
                    }
                }
            }
            notifyGroupChange(busId, groupId, updatedState);
            notifyAffectedDevices(affectedMask);
        }
        return err;
    }
    uint8_t restoreLevel;
    {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        restoreLevel = m_groupStates[busId][groupId].lastLevel;
        if (restoreLevel == 0 || restoreLevel > 254)
            restoreLevel = 254;
    }
    return setGroupBrightness(busId, groupId, restoreLevel);
}

esp_err_t DaliDeviceRegistry::setDeviceGroupMembership(const DaliLongAddress_t longAddr, const uint8_t groupId,
                                                       const bool assigned) {
    if (groupId >= 16)
        return ESP_ERR_INVALID_ARG;
    const auto intAddrOpt = getInternalAddress(longAddr);
    if (!intAddrOpt)
        return ESP_ERR_NOT_FOUND;

    if (assigned) {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        if (m_groupAssignments.full() && !m_groupAssignments.contains(longAddr)) {
            ESP_LOGE(TAG, "Group assignments map is full, cannot assign 0x%06lX", static_cast<unsigned long>(longAddr));
            return ESP_ERR_NO_MEM;
        }
    }

    const uint8_t shortAddr = intAddrOpt->shortAddr();
    const auto opcode = assigned ? static_cast<OpCode>(0x60 + groupId) : static_cast<OpCode>(0x70 + groupId);

    const esp_err_t err = m_bus.sendGearCommand(DaliAddressType::Short, shortAddr, opcode, true);
    if (err == ESP_OK) {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        bool changed = false;
        if (auto it = m_groupAssignments.find(longAddr); it != m_groupAssignments.end()) {
            if (it->second.test(groupId) != assigned) {
                it->second.set(groupId, assigned);
                changed = true;
            }
        } else if (assigned) {
            if (m_groupAssignments.full()) {
                ESP_LOGE(TAG, "Group assignments map is full, cannot store 0x%06lX",
                         static_cast<unsigned long>(longAddr));
                return ESP_ERR_NO_MEM;
            }
            m_groupAssignments[longAddr].set(groupId, true);
            changed = true;
        }
        if (changed) {
            m_nvsDirty = true;
            m_lastNvsDirtyTsMs = esp_timer_get_time() / 1000;
        }
    }
    return err;
}

esp_err_t DaliDeviceRegistry::setAllGroupAssignments(const GroupAssignments& newAssignments) {
    std::lock_guard<std::mutex> lock(m_registryMutex);
    m_groupAssignments = newAssignments;
    m_nvsDirty = true;
    m_lastNvsDirtyTsMs = esp_timer_get_time() / 1000;
    return ESP_OK;
}

esp_err_t DaliDeviceRegistry::refreshGroupAssignmentsFromBus() {
    ESP_LOGI(TAG, "Refreshing group assignments from DALI bus...");
    ScanCommissionGuard guard(m_scanCommissionActive, m_bus);

    GroupAssignments freshAssignments;

    const uint8_t busId = m_bus.getBusId();
    for (uint8_t sa = 0; sa < 64; ++sa) {
        const auto longAddrOpt = getLongAddress(DaliInternalAddr(busId, sa), false);
        if (!longAddrOpt.has_value()) {
            continue;
        }
        const auto g0_7 = m_bus.queryGear(DaliAddressType::Short, sa, OpCode::QueryGroups0_7);
        if (g0_7.has_value()) {
            const auto g8_15 = m_bus.queryGear(DaliAddressType::Short, sa, OpCode::QueryGroups8_15);
            if (g8_15.has_value()) {
                const uint16_t mask = (static_cast<uint16_t>(*g8_15) << 8) | *g0_7;
                if (!freshAssignments.full() || freshAssignments.contains(*longAddrOpt)) {
                    freshAssignments[*longAddrOpt] = GroupMask(mask);
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(CONFIG_DALI2MQTT_DALI_POLL_DELAY_MS));
    }

    {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        m_groupAssignments = freshAssignments;
        m_nvsDirty = true;
        m_lastNvsDirtyTsMs = esp_timer_get_time() / 1000;
    }
    return ESP_OK;
}

esp_err_t DaliDeviceRegistry::activateScene(const uint8_t, const uint8_t sceneId) {
    if (sceneId >= 16)
        return ESP_ERR_INVALID_ARG;
    const auto op = static_cast<OpCode>(static_cast<uint8_t>(OpCode::GoToScene0) + sceneId);
    const esp_err_t err = m_bus.sendGearCommand(DaliAddressType::Broadcast, 0, op, false);
    if (err == ESP_OK) {
        requestBroadcastSync(400, 100);
    }
    return err;
}

esp_err_t DaliDeviceRegistry::saveSceneLevels(const uint8_t, const uint8_t sceneId, const SceneLevels& levels) const {
    if (sceneId >= 16)
        return ESP_ERR_INVALID_ARG;

    ScanCommissionGuard guard(m_scanCommissionActive, m_bus);
    const uint8_t busId = m_bus.getBusId();
    for (uint8_t sa = 0; sa < 64; ++sa) {
        const uint8_t lvl = levels[sa];
        bool sentCommand = false;
        if (lvl != 255) {
            DaliBusLock lock(m_bus);
            esp_err_t err = m_bus.setDtr0(lvl);
            if (err != ESP_OK)
                return err;

            const auto storeOp = static_cast<OpCode>(0x40 + sceneId);
            err = m_bus.sendGearCommand(DaliAddressType::Short, sa, storeOp, true);
            if (err != ESP_OK)
                return err;
            sentCommand = true;
        } else if (getLongAddress(DaliInternalAddr(busId, sa), false).has_value()) {
            const auto removeOp = static_cast<OpCode>(0x50 + sceneId);
            const esp_err_t err = m_bus.sendGearCommand(DaliAddressType::Short, sa, removeOp, true);
            if (err != ESP_OK)
                return err;
            sentCommand = true;
        }
        if (sentCommand) {
            vTaskDelay(pdMS_TO_TICKS(CONFIG_DALI2MQTT_DALI_POLL_DELAY_MS));
        }
    }
    return ESP_OK;
}

SceneLevels DaliDeviceRegistry::querySceneLevels(const uint8_t, const uint8_t sceneId) const {
    SceneLevels levels{};
    levels.fill(255);
    if (sceneId >= 16)
        return levels;

    ScanCommissionGuard guard(m_scanCommissionActive, m_bus);
    const uint8_t busId = m_bus.getBusId();
    for (uint8_t sa = 0; sa < 64; ++sa) {
        if (!getLongAddress(DaliInternalAddr(busId, sa), false).has_value()) {
            continue;
        }
        const auto queryOp = static_cast<OpCode>(0xB0 + sceneId);
        const auto res = m_bus.queryGear(DaliAddressType::Short, sa, queryOp);
        if (res.has_value()) {
            levels[sa] = *res;
        }
        vTaskDelay(pdMS_TO_TICKS(CONFIG_DALI2MQTT_DALI_POLL_DELAY_MS));
    }
    return levels;
}

void DaliDeviceRegistry::requestSync(const DaliInternalAddr addr, const uint32_t delayMs) {
    if (!addr.isAssigned())
        return;

    std::lock_guard<std::mutex> lock(m_queueMutex);
    if (delayMs == 0) {
        if (!m_prioritySyncSet.contains(addr) && !m_prioritySyncQueue.full()) {
            m_prioritySyncQueue.push(addr);
            m_prioritySyncSet.insert(addr);
        }
    } else {
        const int64_t nowMs = esp_timer_get_time() / 1000;
        if (!m_deferredSyncRequests.full()) {
            m_deferredSyncRequests.push_back({addr, nowMs + delayMs});
        }
    }
}

void DaliDeviceRegistry::pollTaskRunner(void* arg) {
    static_cast<DaliDeviceRegistry*>(arg)->pollLoop();
}

[[noreturn]] void DaliDeviceRegistry::pollLoop() {
    ESP_LOGI(TAG, "DALI Polling task running");

    while (true) {
        if (m_scanCommissionActive.load(std::memory_order_relaxed) || m_paused.load(std::memory_order_acquire)) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        const int64_t nowMs = esp_timer_get_time() / 1000;
        handleDeferredNvsFlush(nowMs);

        std::optional<DaliInternalAddr> targetAddr;
        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            auto it = m_deferredSyncRequests.begin();
            while (it != m_deferredSyncRequests.end()) {
                if (nowMs >= it->executeAtTsMs) {
                    if (!m_prioritySyncSet.contains(it->addr) && !m_prioritySyncQueue.full()) {
                        m_prioritySyncQueue.push(it->addr);
                        m_prioritySyncSet.insert(it->addr);
                    }
                    it = m_deferredSyncRequests.erase(it);
                } else {
                    ++it;
                }
            }

            if (!m_prioritySyncQueue.empty()) {
                targetAddr = m_prioritySyncQueue.front();
                m_prioritySyncQueue.pop();
                m_prioritySyncSet.erase(*targetAddr);
            }
        }

        if (targetAddr.has_value()) {
            pollSingleDevice(*targetAddr);
            vTaskDelay(pdMS_TO_TICKS(CONFIG_DALI2MQTT_DALI_POLL_DELAY_MS));
            continue;
        }

        DaliInternalAddr rrTarget{};
        bool hasTarget = false;
        size_t totalDevices = 1;

        {
            std::lock_guard<std::mutex> lock(m_registryMutex);
            totalDevices = m_devices.size();
            if (totalDevices > 0) {
                for (size_t attempts = 0; attempts < totalDevices; ++attempts) {
                    if (m_roundRobinIndex >= totalDevices)
                        m_roundRobinIndex = 0;

                    const auto& dev = m_devices[m_roundRobinIndex++];
                    if (etl::holds_alternative<ControlGear>(dev)) {
                        rrTarget = getIdentity(dev).internalAddress;
                        hasTarget = true;
                        break;
                    }
                }
            }
        }

        if (hasTarget && rrTarget.isAssigned()) {
            pollSingleDevice(rrTarget);
        }

        const uint32_t pollCycleMs = m_pollIntervalMs.load(std::memory_order_relaxed);
        const uint32_t count = (totalDevices > 0) ? static_cast<uint32_t>(totalDevices) : 64;
        constexpr uint32_t minDelayMs = 100;
        constexpr uint32_t maxDelayMs = 15000;
        const uint32_t stepDelayMs = std::clamp(pollCycleMs / count, minDelayMs, maxDelayMs);
        vTaskDelay(pdMS_TO_TICKS(stepDelayMs));
    }
}

esp_err_t DaliDeviceRegistry::removeDevice(const DaliLongAddress_t longAddr, DaliInternalAddr* outAddr,
                                           bool* outIsInput) {
    auto isBusy = [this]() noexcept {
        return getOperationStatus() != DaliOperationStatus::Idle || m_paused.load(std::memory_order_acquire);
    };

    if (isBusy() || m_scanCommissionActive.load(std::memory_order_acquire)) {
        return ESP_ERR_INVALID_STATE;
    }

    ScanCommissionGuard guard(m_scanCommissionActive, m_bus);
    if (isBusy()) {
        return ESP_ERR_INVALID_STATE;
    }

    DaliDevice backupDev{};
    std::optional<GroupMask> backupGroups;
    DaliInternalAddr removedAddr{};
    bool isInput = false;
    size_t clearedMapIdx = m_internalToLongMap.size();

    {
        std::lock_guard<std::mutex> lock(m_registryMutex);

        const auto it = std::ranges::find_if(
            m_devices, [longAddr](const DaliDevice& d) { return getIdentity(d).longAddress == longAddr; });
        if (it == m_devices.end()) {
            return ESP_ERR_NOT_FOUND;
        }

        isInput = etl::holds_alternative<InputDevice>(*it);
        removedAddr = getIdentity(*it).internalAddress;
        backupDev = *it;

        if (removedAddr.bus() < BusCount && removedAddr.isAssigned()) {
            size_t mapIdx = (removedAddr.bus() * 64) + removedAddr.shortAddr();
            if (isInput) {
                mapIdx += (BusCount * 64);
            }
            if (mapIdx < m_internalToLongMap.size() && m_internalToLongMap[mapIdx] == longAddr) {
                m_internalToLongMap[mapIdx] = InvalidLongAddr;
                clearedMapIdx = mapIdx;
            }
        }

        if (const auto grpIt = m_groupAssignments.find(longAddr); grpIt != m_groupAssignments.end()) {
            backupGroups = grpIt->second;
            m_groupAssignments.erase(grpIt);
        }

        m_devices.erase(it);
    }

    if (const esp_err_t err = saveAddressMapToNvs(); err != ESP_OK) {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        if (!m_devices.full()) {
            m_devices.push_back(backupDev);
            if (clearedMapIdx < m_internalToLongMap.size()) {
                m_internalToLongMap[clearedMapIdx] = longAddr;
            }
            if (backupGroups.has_value() && !m_groupAssignments.full()) {
                m_groupAssignments[longAddr] = *backupGroups;
            }
        }
        return err;
    }

    if (outAddr) {
        *outAddr = removedAddr;
    }
    if (outIsInput) {
        *outIsInput = isInput;
    }

    ESP_LOGI(TAG, "Device 0x%06lX manually removed from registry and NVS.", static_cast<unsigned long>(longAddr));
    return ESP_OK;
}
void DaliDeviceRegistry::requestBroadcastSync(const uint32_t baseDelayMs, const uint32_t staggerStepMs) {
    std::lock_guard<std::mutex> lock(m_registryMutex);
    uint32_t currentDelay = baseDelayMs;

    for (const auto& dev : m_devices) {
        if (etl::holds_alternative<ControlGear>(dev)) {
            requestSync(getIdentity(dev).internalAddress, currentDelay);
            currentDelay += staggerStepMs;
        }
    }
}
void DaliDeviceRegistry::pollSingleDevice(const DaliInternalAddr addr) {
    const auto levelOpt = m_bus.queryGear(DaliAddressType::Short, addr.shortAddr(), OpCode::QueryActualLevel);
    const bool isOnline = levelOpt.has_value();

    std::optional<uint8_t> statusOpt;
    if (isOnline) {
        statusOpt = m_bus.queryGear(DaliAddressType::Short, addr.shortAddr(), OpCode::QueryStatus);
    }

    ControlGear copyGear;
    bool shouldNotify = false;
    bool needFetchMetadata = false;

    {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        for (auto& dev : m_devices) {
            auto* gear = etl::get_if<ControlGear>(&dev);
            if (!gear || gear->internalAddress != addr)
                continue;

            const bool availChanged = (gear->available != isOnline);
            gear->available = isOnline;

            if (isOnline) {
                const bool isMask = (*levelOpt == 255);
                uint8_t effectiveLevel = gear->currentLevel;
                if (!isMask) {
                    effectiveLevel = *levelOpt;
                } else if (statusOpt.has_value() && ((*statusOpt & 0x04) == 0)) {
                    effectiveLevel = 0;
                }

                const bool levelChanged = (gear->currentLevel != effectiveLevel);
                const bool statusChanged = statusOpt.has_value() && (gear->statusByte != *statusOpt);

                gear->currentLevel = effectiveLevel;
                if (statusOpt.has_value()) {
                    gear->statusByte = *statusOpt;
                }
                if (!isMask && effectiveLevel > 0 && effectiveLevel <= 254)
                    gear->lastLevel = effectiveLevel;

                if (!gear->staticDataLoaded) {
                    needFetchMetadata = true;
                }

                if (levelChanged || statusChanged || availChanged || gear->initialSyncNeeded) {
                    gear->initialSyncNeeded = false;
                    copyGear = *gear;
                    shouldNotify = true;
                }
            } else if (availChanged) {
                copyGear = *gear;
                shouldNotify = true;
            }
            break;
        }
    }

    if (needFetchMetadata) {
        auto [minLevel, maxLevel, powerOnLevel, systemFailureLevel, deviceType, color, gtin] =
            queryDeviceMetadataFromBus(addr.shortAddr());

        ControlGear gearForAttributes;
        bool hasGearForAttributes = false;
        {
            std::lock_guard<std::mutex> lock(m_registryMutex);
            for (auto& dev : m_devices) {
                auto* gear = etl::get_if<ControlGear>(&dev);
                if (!gear || gear->internalAddress != addr)
                    continue;

                gear->minLevel = minLevel;
                gear->maxLevel = maxLevel;
                gear->powerOnLevel = powerOnLevel;
                gear->systemFailureLevel = systemFailureLevel;
                gear->deviceType = deviceType;
                gear->color = color;
                gear->gtin = gtin;
                gear->staticDataLoaded = true;

                m_nvsDirty = true;
                m_lastNvsDirtyTsMs = esp_timer_get_time() / 1000;

                gearForAttributes = *gear;
                hasGearForAttributes = true;
                break;
            }
        }
        if (hasGearForAttributes && m_attributesCb) {
            m_attributesCb(gearForAttributes, m_attributesCtx);
        }
    }

    if (shouldNotify) {
        notifyDeviceChange(copyGear);
    }
}

void DaliDeviceRegistry::scanBus() {
    ESP_LOGI(TAG, "Starting non-destructive DALI bus scan...");
    ScanCommissionGuard guard(m_scanCommissionActive, m_bus);

    ShortAddrMask seenGears;
    ShortAddrMask seenInputs;

    const uint8_t busId = m_bus.getBusId();

    for (uint8_t sa = 0; sa < 64; ++sa) {
        const auto statusOpt = m_bus.queryGear(DaliAddressType::Short, sa, OpCode::QueryStatus);
        if (statusOpt.has_value()) {
            seenGears.set(sa);
            const uint8_t devStatus = *statusOpt;

            const auto h = m_bus.queryGear(DaliAddressType::Short, sa, OpCode::QueryRandomAddrH);
            const auto m = m_bus.queryGear(DaliAddressType::Short, sa, OpCode::QueryRandomAddrM);
            const auto l = m_bus.queryGear(DaliAddressType::Short, sa, OpCode::QueryRandomAddrL);
            const uint32_t rawRandom =
                (h && m && l) ? ((static_cast<uint32_t>(*h) << 16) | (static_cast<uint32_t>(*m) << 8) | (*l))
                              : 0xFFFFFF;

            const auto existingLa = getLongAddress(DaliInternalAddr(busId, sa), false);
            DaliLongAddress_t longAddr;

            if (rawRandom != 0xFFFFFF && rawRandom != 0x000000) {
                longAddr = rawRandom;
            } else if (existingLa.has_value() && *existingLa != InvalidLongAddr) {
                longAddr = *existingLa;
            } else {
                longAddr = (0xFE0000 | (static_cast<uint32_t>(busId) << 8) | sa);
            }

            {
                std::lock_guard<std::mutex> lock(m_registryMutex);
                for (auto it = m_devices.begin(); it != m_devices.end();) {
                    auto* otherGear = etl::get_if<ControlGear>(&(*it));
                    if (otherGear && otherGear->internalAddress == DaliInternalAddr(busId, sa) &&
                        otherGear->longAddress != longAddr) {
                        m_groupAssignments.erase(otherGear->longAddress);
                        it = m_devices.erase(it);
                    } else {
                        ++it;
                    }
                }
                auto it = std::ranges::find_if(m_devices, [longAddr](const DaliDevice& dev) {
                    return etl::holds_alternative<ControlGear>(dev) && getIdentity(dev).longAddress == longAddr;
                });

                if (it != m_devices.end()) {
                    auto& gear = etl::get<ControlGear>(*it);
                    const uint8_t oldSa = gear.internalAddress.shortAddr();
                    if (oldSa != sa && oldSa < 64) {
                        m_internalToLongMap[(busId * 64) + oldSa] = InvalidLongAddr;
                    }
                    gear.internalAddress = DaliInternalAddr(busId, sa);
                    gear.statusByte = devStatus;
                    gear.available = true;
                    gear.staticDataLoaded = false;
                    gear.initialSyncNeeded = true;
                    m_internalToLongMap[(busId * 64) + sa] = longAddr;
                } else if (!m_devices.full()) {
                    ControlGear gear;
                    gear.longAddress = longAddr;
                    gear.internalAddress = DaliInternalAddr(busId, sa);
                    gear.statusByte = devStatus;
                    gear.available = true;
                    gear.initialSyncNeeded = true;
                    m_devices.push_back(gear);
                    m_internalToLongMap[(busId * 64) + sa] = longAddr;
                }
            }
            requestSync(DaliInternalAddr(busId, sa), 0);
            ESP_LOGI(TAG, "Gear detected at SA %d (LA: 0x%06lX)", sa, longAddr);
        }

        if (m_bus.queryDevice(sa, DeviceOpCode::QueryDeviceStatus).has_value()) {
            seenInputs.set(sa);
            const auto h = m_bus.queryDevice(sa, DeviceOpCode::QueryRandomAddrH);
            const auto m = m_bus.queryDevice(sa, DeviceOpCode::QueryRandomAddrM);
            const auto l = m_bus.queryDevice(sa, DeviceOpCode::QueryRandomAddrL);
            const uint32_t rawRandom =
                (h && m && l) ? ((static_cast<uint32_t>(*h) << 16) | (static_cast<uint32_t>(*m) << 8) | (*l))
                              : 0xFFFFFF;

            const auto existingInputLa = getLongAddress(DaliInternalAddr(busId, sa), true);
            DaliLongAddress_t longAddr;
            if (rawRandom != 0xFFFFFF && rawRandom != 0x000000) {
                longAddr = rawRandom;
            } else if (existingInputLa.has_value() && *existingInputLa != InvalidLongAddr) {
                longAddr = *existingInputLa;
            } else {
                longAddr = (0xFD0000 | (static_cast<uint32_t>(busId) << 8) | sa);
            }

            {
                std::lock_guard<std::mutex> lock(m_registryMutex);
                for (auto it = m_devices.begin(); it != m_devices.end();) {
                    auto* otherInput = etl::get_if<InputDevice>(&(*it));
                    if (otherInput && otherInput->internalAddress == DaliInternalAddr(busId, sa) &&
                        otherInput->longAddress != longAddr) {
                        it = m_devices.erase(it);
                    } else {
                        ++it;
                    }
                }
                auto it = std::ranges::find_if(m_devices, [longAddr](const DaliDevice& dev) {
                    return etl::holds_alternative<InputDevice>(dev) && getIdentity(dev).longAddress == longAddr;
                });

                if (it != m_devices.end()) {
                    auto& input = etl::get<InputDevice>(*it);
                    const uint8_t oldSa = input.internalAddress.shortAddr();
                    if (oldSa != sa && oldSa < 64) {
                        m_internalToLongMap[(busId * 64) + oldSa + (BusCount * 64)] = InvalidLongAddr;
                    }
                    input.internalAddress = DaliInternalAddr(busId, sa);
                    input.available = true;
                    m_internalToLongMap[(busId * 64) + sa + (BusCount * 64)] = longAddr;
                } else if (!m_devices.full()) {
                    InputDevice input;
                    input.longAddress = longAddr;
                    input.internalAddress = DaliInternalAddr(busId, sa);
                    input.available = true;
                    m_devices.push_back(input);
                    m_internalToLongMap[(busId * 64) + sa + (BusCount * 64)] = longAddr;
                }
            }
            ESP_LOGI(TAG, "Input Device detected at SA %d (LA: 0x%06lX)", sa, longAddr);
        }

        vTaskDelay(pdMS_TO_TICKS(CONFIG_DALI2MQTT_DALI_POLL_DELAY_MS));
    }

    {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        for (auto& dev : m_devices) {
            auto& id = getIdentity(dev);
            if (id.internalAddress.bus() != busId)
                continue;

            const uint8_t sa = id.internalAddress.shortAddr();
            if (etl::holds_alternative<ControlGear>(dev)) {
                if (sa < 64 && !seenGears.test(sa)) {
                    id.available = false;
                }
            } else if (etl::holds_alternative<InputDevice>(dev)) {
                if (sa < 64 && !seenInputs.test(sa)) {
                    id.available = false;
                }
            }
        }
        m_nvsDirty = true;
        m_lastNvsDirtyTsMs = esp_timer_get_time() / 1000;
    }

    saveAddressMapToNvs();
    ESP_LOGI(TAG, "Scan completed. Total devices retained in registry: %zu", m_devices.size());
}

void DaliDeviceRegistry::commissionNewDevices() {
    ESP_LOGI(TAG, "Starting DALI Commissioning (Control Gear)...");
    ScanCommissionGuard guard(m_scanCommissionActive, m_bus);

    QuiescentModeGuard quiescentGuard(m_bus);
    m_bus.sendDeviceSpecial(DeviceSpecialOpCode::Terminate, 0x00, false);
    vTaskDelay(pdMS_TO_TICKS(50));

    ShortAddrMask occupiedAddresses;
    for (uint8_t sa = 0; sa < 64; ++sa) {
        if (m_bus.queryGear(DaliAddressType::Short, sa, OpCode::QueryControlGear).has_value()) {
            occupiedAddresses.set(sa);
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    ESP_LOGI(TAG, "Occupied short addresses: %zu/64", occupiedAddresses.count());

    if (occupiedAddresses.all()) {
        ESP_LOGW(TAG, "No free short addresses available on bus (all 64 are occupied).");
        return;
    }

    m_bus.sendGearSpecial(SpecialOpCode::Terminate, 0, false);
    m_bus.sendGearSpecial(SpecialOpCode::Terminate, 0, false);

    m_bus.sendGearSpecial(SpecialOpCode::Initialise, 0xFF, true);
    m_bus.sendDeviceSpecial(DeviceSpecialOpCode::Terminate, 0x00, false);
    vTaskDelay(pdMS_TO_TICKS(50));
    m_bus.sendGearSpecial(SpecialOpCode::Randomise, 0, true);

    vTaskDelay(pdMS_TO_TICKS(100));

    uint8_t newlyAssignedCount = 0;
    uint8_t clashRetries = 0;
    uint8_t verifyRetries = 0;
    DaliLongAddress_t lastFailedLongAddr = InvalidLongAddr;

    while (occupiedAddresses.count() < 64) {
        const uint32_t longAddr = m_bus.findAddressBinarySearch(false);
        if (longAddr == ClashLongAddr) {
            if (++clashRetries <= 3) {
                ESP_LOGW(TAG, "Clash detected (devices share identical random address). Re-randomising...");
                m_bus.sendGearSpecial(SpecialOpCode::Randomise, 0, true);
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            break;
        }

        if (longAddr == InvalidLongAddr) {
            break;
        }

        clashRetries = 0;

        uint8_t targetShortAddr = 64;
        for (uint8_t sa = 0; sa < 64; ++sa) {
            if (!occupiedAddresses.test(sa)) {
                targetShortAddr = sa;
                break;
            }
        }

        if (targetShortAddr >= 64) {
            ESP_LOGW(TAG, "Ran out of short addresses during commissioning.");
            break;
        }

        const uint8_t progByte = static_cast<uint8_t>((targetShortAddr << 1) | 0x01);
        m_bus.sendGearSpecial(SpecialOpCode::ProgramShortAddr, progByte, true);

        const auto verifyResp = m_bus.queryGearSpecial(SpecialOpCode::VerifyShortAddr, progByte);
        if (verifyResp.has_value()) {
            ESP_LOGI(TAG, "Successfully assigned Short Addr %d to Device 0x%06lX", targetShortAddr, longAddr);
            occupiedAddresses.set(targetShortAddr);
            newlyAssignedCount++;
            verifyRetries = 0;
            lastFailedLongAddr = InvalidLongAddr;
            m_bus.sendGearSpecial(SpecialOpCode::Withdraw, 0, false);
        } else {
            if (longAddr == lastFailedLongAddr) {
                ++verifyRetries;
            } else {
                lastFailedLongAddr = longAddr;
                verifyRetries = 1;
            }
            if (verifyRetries > 3) {
                ESP_LOGE(TAG, "Device 0x%06lX did not withdraw after verify failures; aborting commissioning",
                         longAddr);
                break;
            }
            ESP_LOGE(TAG, "Verify failed for Short Addr %d (Device 0x%06lX, attempt %u/3)", targetShortAddr, longAddr,
                     verifyRetries);
            if (verifyRetries == 3) {
                m_bus.sendGearSpecial(SpecialOpCode::Withdraw, 0, false);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }

    m_bus.sendGearSpecial(SpecialOpCode::Terminate, 0, false);
    vTaskDelay(pdMS_TO_TICKS(50));

    ESP_LOGI(TAG, "Commissioning complete. Newly assigned devices: %u", newlyAssignedCount);
    scanBus();
}

void DaliDeviceRegistry::commission24BitDevices() {
    ESP_LOGI(TAG, "Starting DALI Commissioning (Input Devices)...");
    ScanCommissionGuard guard(m_scanCommissionActive, m_bus);
    QuiescentModeGuard quiescentGuard(m_bus);

    m_bus.sendGearSpecial(SpecialOpCode::Terminate, 0, false);
    vTaskDelay(pdMS_TO_TICKS(50));

    ShortAddrMask occupiedInputAddresses;
    for (uint8_t sa = 0; sa < 64; ++sa) {
        if (m_bus.queryDevice(sa, DeviceOpCode::QueryDeviceStatus).has_value()) {
            occupiedInputAddresses.set(sa);
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    ESP_LOGI(TAG, "Occupied Input Device addresses: %zu/64", occupiedInputAddresses.count());

    if (occupiedInputAddresses.all()) {
        ESP_LOGW(TAG, "All 64 input device addresses are occupied.");
        return;
    }
    m_bus.sendDeviceSpecial(DeviceSpecialOpCode::Terminate, 0x00, false);
    m_bus.sendDeviceSpecial(DeviceSpecialOpCode::Initialise, 0x7F, true);
    m_bus.sendGearSpecial(SpecialOpCode::Terminate, 0, false);
    vTaskDelay(pdMS_TO_TICKS(50));
    m_bus.sendDeviceSpecial(DeviceSpecialOpCode::Randomise, 0x00, true);

    vTaskDelay(pdMS_TO_TICKS(100));

    uint8_t newlyAssignedCount = 0;
    uint8_t clashRetries = 0;
    uint8_t verifyRetries = 0;
    DaliLongAddress_t lastFailedLongAddr = InvalidLongAddr;

    while (occupiedInputAddresses.count() < 64) {
        const uint32_t longAddr = m_bus.findAddressBinarySearch(true);

        if (longAddr == ClashLongAddr) {
            if (++clashRetries <= 3) {
                ESP_LOGW(TAG, "Input device clash detected. Re-randomising...");
                m_bus.sendDeviceSpecial(DeviceSpecialOpCode::Randomise, 0x00, true);
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            break;
        }

        if (longAddr == InvalidLongAddr) {
            break;
        }
        clashRetries = 0;

        uint8_t targetShortAddr = 64;
        for (uint8_t sa = 0; sa < 64; ++sa) {
            if (!occupiedInputAddresses.test(sa)) {
                targetShortAddr = sa;
                break;
            }
        }

        if (targetShortAddr >= 64)
            break;

        const uint8_t progByte = targetShortAddr;
        m_bus.sendDeviceSpecial(DeviceSpecialOpCode::ProgramShortAddr, progByte, true);

        const uint32_t verifyFrame =
            (0xC1U << 16) | (static_cast<uint32_t>(DeviceSpecialOpCode::VerifyShortAddr) << 8) | progByte;
        const auto verifyResp = m_bus.queryRaw(verifyFrame, 24);

        if (verifyResp.has_value()) {
            ESP_LOGI(TAG, "Assigned Short Addr %d to Input Device 0x%06lX", targetShortAddr, longAddr);
            occupiedInputAddresses.set(targetShortAddr);
            newlyAssignedCount++;
            verifyRetries = 0;
            lastFailedLongAddr = InvalidLongAddr;
            m_bus.sendDeviceSpecial(DeviceSpecialOpCode::Withdraw, 0x00, false);
        } else {
            if (longAddr == lastFailedLongAddr) {
                ++verifyRetries;
            } else {
                lastFailedLongAddr = longAddr;
                verifyRetries = 1;
            }
            if (verifyRetries > 3) {
                ESP_LOGE(TAG, "Input Device 0x%06lX did not withdraw after verify failures; aborting commissioning",
                         longAddr);
                break;
            }
            ESP_LOGE(TAG, "Verify failed for Input Device 0x%06lX (attempt %u/3)", longAddr, verifyRetries);
            if (verifyRetries == 3) {
                m_bus.sendDeviceSpecial(DeviceSpecialOpCode::Withdraw, 0x00, false);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    m_bus.sendDeviceSpecial(DeviceSpecialOpCode::Terminate, 0x00, false);
    vTaskDelay(pdMS_TO_TICKS(200));
    ESP_LOGI(TAG, "Input Device Commissioning complete. Newly assigned: %u", newlyAssignedCount);

    scanBus();
}

void DaliDeviceRegistry::getGroupColorCapabilities(const uint8_t busId, const uint8_t groupId, bool& supportsTc,
                                                   bool& supportsRgb, bool& supportsRgbw) const {
    supportsTc = false;
    supportsRgb = false;
    supportsRgbw = false;
    std::lock_guard<std::mutex> lock(m_registryMutex);
    for (const auto& dev : m_devices) {
        if (const auto* gear = etl::get_if<ControlGear>(&dev)) {
            if (gear->internalAddress.bus() != busId || !gear->color.has_value())
                continue;
            auto it = m_groupAssignments.find(gear->longAddress);
            if (it != m_groupAssignments.end() && it->second.test(groupId)) {
                if (gear->color->supportsTc)
                    supportsTc = true;
                if (gear->color->supportsRgb) {
                    supportsRgb = true;
                    if (gear->color->rgbChannels >= 4)
                        supportsRgbw = true;
                }
            }
        }
    }
}

bool DaliDeviceRegistry::loadAddressMapFromNvs() {
    NvsHandle nvs(NVS_DALI_NAMESPACE, NVS_READONLY);
    if (!nvs)
        return false;

    size_t requiredSize = 0;
    if (nvs_get_blob(nvs.get(), NVS_MAP_KEY, nullptr, &requiredSize) != ESP_OK || requiredSize == 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_registryMutex);

    size_t maxBytes = m_nvsBlobScratchpad.size() * sizeof(AddressMapBlobItem);
    size_t bytesToRead = std::min(requiredSize, maxBytes);

    if (nvs_get_blob(nvs.get(), NVS_MAP_KEY, m_nvsBlobScratchpad.data(), &bytesToRead) != ESP_OK) {
        return false;
    }

    const size_t count = bytesToRead / sizeof(AddressMapBlobItem);
    m_devices.clear();
    m_groupAssignments.clear();
    m_internalToLongMap.fill(InvalidLongAddr);

    for (size_t i = 0; i < count; ++i) {
        if (m_devices.full()) {
            ESP_LOGW(TAG, "Registry capacity reached while loading NVS cache");
            break;
        }

        const auto& item = m_nvsBlobScratchpad[i];
        const DaliInternalAddr addr(item.internalAddress);
        if (addr.bus() >= BusCount || !addr.isAssigned()) {
            ESP_LOGW(TAG, "Skipping NVS entry 0x%06lX with invalid internal address 0x%04X", item.longAddress,
                     item.internalAddress);
            continue;
        }

        const size_t baseIdx = (addr.bus() * 64) + addr.shortAddr();
        const size_t mapIdx = item.isInput ? (baseIdx + (BusCount * 64)) : baseIdx;
        if (mapIdx >= m_internalToLongMap.size()) {
            continue;
        }

        char safeGtin[sizeof(item.gtin) + 1]{};
        memcpy(safeGtin, item.gtin, sizeof(item.gtin));
        safeGtin[sizeof(item.gtin)] = '\0';

        if (!item.isInput && item.groupMask != 0 && !m_groupAssignments.full()) {
            m_groupAssignments[item.longAddress] = GroupMask(item.groupMask);
        }
        if (item.isInput) {
            InputDevice dev;
            dev.longAddress = item.longAddress;
            dev.internalAddress = addr;
            dev.gtin = safeGtin;
            dev.available = false;
            m_devices.push_back(dev);
            m_internalToLongMap[mapIdx] = item.longAddress;
        } else {
            ControlGear gear;
            gear.longAddress = item.longAddress;
            gear.internalAddress = addr;
            gear.gtin = safeGtin;
            gear.minLevel = item.minLevel;
            gear.maxLevel = item.maxLevel;
            gear.powerOnLevel = item.powerOnLevel;
            gear.systemFailureLevel = item.systemFailureLevel;
            if (item.deviceType != 0xFF)
                gear.deviceType = item.deviceType;
            if (item.supportsRgb || item.supportsTc) {
                const uint8_t channels =
                    (item.supportsRgb && item.rgbChannels < 3) ? static_cast<uint8_t>(3) : item.rgbChannels;
                gear.color = ColorFeatures{
                    .supportsRgb = item.supportsRgb, .supportsTc = item.supportsTc, .rgbChannels = channels};
            }
            gear.staticDataLoaded = !(item.supportsRgb && item.rgbChannels == 0);
            gear.available = false;
            m_devices.push_back(gear);
            m_internalToLongMap[mapIdx] = item.longAddress;
        }
    }

    ESP_LOGI(TAG, "Loaded %zu devices from NVS cache", m_devices.size());
    return true;
}

esp_err_t DaliDeviceRegistry::saveAddressMapToNvs() {
    std::lock_guard<std::mutex> nvsLock(m_nvsWriteMutex);
    const NvsHandle nvs(NVS_DALI_NAMESPACE, NVS_READWRITE);
    if (!nvs)
        return ESP_FAIL;

    size_t count = 0;

    {
        std::lock_guard<std::mutex> regLock(m_registryMutex);
        m_nvsDirty = false;

        for (const auto& dev : m_devices) {
            if (count >= m_nvsBlobScratchpad.size())
                break;

            AddressMapBlobItem& item = m_nvsBlobScratchpad[count];
            item = {};

            const auto& id = getIdentity(dev);
            item.longAddress = id.longAddress;
            item.internalAddress = id.internalAddress.value;
            strncpy(item.gtin, id.gtin.c_str(), sizeof(item.gtin) - 1);

            auto grpIt = m_groupAssignments.find(id.longAddress);
            if (grpIt != m_groupAssignments.end()) {
                item.groupMask = static_cast<uint16_t>(grpIt->second.to_ulong());
            } else {
                item.groupMask = 0;
            }

            if (const auto* gear = etl::get_if<ControlGear>(&dev)) {
                item.isInput = false;
                item.deviceType = gear->deviceType.value_or(0xFF);
                item.minLevel = gear->minLevel;
                item.maxLevel = gear->maxLevel;
                item.powerOnLevel = gear->powerOnLevel;
                item.systemFailureLevel = gear->systemFailureLevel;
                if (gear->color.has_value()) {
                    item.supportsRgb = gear->color->supportsRgb;
                    item.supportsTc = gear->color->supportsTc;
                    item.rgbChannels = gear->color->rgbChannels;
                }
            } else {
                item.isInput = true;
                item.deviceType = 0xFF;
            }
            count++;
        }
    }

    esp_err_t err = ESP_OK;
    if (count == 0) {
        err = nvs_erase_key(nvs.get(), NVS_MAP_KEY);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
    } else {
        err = nvs_set_blob(nvs.get(), NVS_MAP_KEY, m_nvsBlobScratchpad.data(), count * sizeof(AddressMapBlobItem));
    }

    if (err == ESP_OK) {
        err = nvs_commit(nvs.get());
    }

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Successfully saved %zu devices to NVS blob", count);
    } else {
        {
            std::lock_guard<std::mutex> regLock(m_registryMutex);
            m_nvsDirty = true;
            m_lastNvsDirtyTsMs = esp_timer_get_time() / 1000;
        }
        ESP_LOGE(TAG, "Failed to save devices to NVS: %s", esp_err_to_name(err));
    }

    return err;
}

void DaliDeviceRegistry::handleDeferredNvsFlush(const int64_t nowMs) {
    constexpr int64_t FLUSH_DEBOUNCE_MS = 60'000;
    bool shouldFlush = false;

    {
        std::lock_guard<std::mutex> lock(m_registryMutex);
        if (m_nvsDirty && (nowMs - m_lastNvsDirtyTsMs > FLUSH_DEBOUNCE_MS)) {
            m_nvsDirty = false;
            shouldFlush = true;
        }
    }

    if (shouldFlush) {
        saveAddressMapToNvs();
    }
}

StaticMetadata DaliDeviceRegistry::queryDeviceMetadataFromBus(const uint8_t sa) const {
    StaticMetadata meta{};

    const auto minOpt = m_bus.queryGear(DaliAddressType::Short, sa, OpCode::QueryMinLevel);
    const auto maxOpt = m_bus.queryGear(DaliAddressType::Short, sa, OpCode::QueryMaxLevel);
    const auto pOnOpt = m_bus.queryGear(DaliAddressType::Short, sa, OpCode::QueryPowerOnLevel);
    const auto sysFailOpt = m_bus.queryGear(DaliAddressType::Short, sa, OpCode::QuerySystemFailureLevel);
    const auto dtOpt = m_bus.queryGear(DaliAddressType::Short, sa, OpCode::QueryDeviceType);

    if (minOpt)
        meta.minLevel = *minOpt;
    if (maxOpt)
        meta.maxLevel = *maxOpt;
    if (pOnOpt)
        meta.powerOnLevel = *pOnOpt;
    if (sysFailOpt)
        meta.systemFailureLevel = *sysFailOpt;
    if (dtOpt)
        meta.deviceType = *dtOpt;

    const uint8_t dt = meta.deviceType.value_or(0xFF);
    if (dt == 8 || dt == 255) {
        DaliBusLock busLock(m_bus);
        if (m_bus.sendGearSpecial(SpecialOpCode::EnableDeviceTypeX, 8) == ESP_OK) {
            auto colourTypeOpt =
                m_bus.queryGear(DaliAddressType::Short, sa, static_cast<OpCode>(DT8OpCode::QueryColourType));

            if (colourTypeOpt.has_value()) {
                const uint8_t val = *colourTypeOpt;
                ColorFeatures cf;
                cf.supportsTc = (val & 0x02) != 0;
                const uint8_t rgbwafChannels = (val >> 5) & 0x07;
                cf.supportsRgb = (rgbwafChannels >= 3);
                cf.rgbChannels = rgbwafChannels;

                if (cf.supportsTc || cf.supportsRgb) {
                    meta.color = cf;
                    meta.deviceType = 8;
                }
            }
        }
    }

    uint8_t gtinRaw[6] = {0};
    if (m_bus.readMemoryBlock(sa, 0, 0x03, gtinRaw, sizeof(gtinRaw))) {
        char buf[13];
        snprintf(buf, sizeof(buf), "%02X%02X%02X%02X%02X%02X", gtinRaw[0], gtinRaw[1], gtinRaw[2], gtinRaw[3],
                 gtinRaw[4], gtinRaw[5]);

        etl::string<16> gtinStr(buf);
        if (gtinStr != "FFFFFFFFFFFF" && gtinStr != "000000000000") {
            meta.gtin = gtinStr;
        }
    }

    return meta;
}
} // namespace daliMQTT
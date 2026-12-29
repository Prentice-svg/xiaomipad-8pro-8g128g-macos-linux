// SPDX-License-Identifier: BSD-2-Clause-Patent
// DIO4485 SBU/USB2 switch on i2c3 (gpio44/45 at 0x42): 1-byte register addresses (no regmap paging), USB2 kept enabled in all modes.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <Sm8750TlmmPins.h>
#include <Sm8750Usbss.h>
#include "PianoUsbHostBoard.h"
#include "Usbss.h"

namespace {

using namespace sm8750usbss;

constexpr uint8_t kDioSwitchEnable = 0x04;
constexpr uint8_t kDioSwitchSelect = 0x05;
constexpr uint8_t kDioDevice = 0x80;
constexpr uint8_t kDioSbu = 0x60;
constexpr uint8_t kDioUsb = 0x18;
constexpr uint8_t kDioSelSbuReverse = 0x60;
constexpr uint8_t kDioSelUsb = 0x18;

sm8750tlmm::I2cBus gBus;
IOLock *gLock;

int readByte(uint8_t reg, uint8_t *value)
{
    return gBus.read(uint8_t(pianousb::muxAddress), reg, value, 1);
}

int writeByte(uint8_t reg, uint8_t value)
{
    const uint8_t tx[] = {reg, value};
    return gBus.write(uint8_t(pianousb::muxAddress), tx, sizeof tx);
}

template <class Sequence>
int run(Sequence sequence)
{
    IOLock *lock = __atomic_load_n(&gLock, __ATOMIC_ACQUIRE);
    if (!lock) {
        IOLock *const made = IOLockAlloc();
        if (!made) return kErrNoDev;
        if (__atomic_compare_exchange_n(&gLock, &lock, made, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) lock = made;
        else IOLockFree(made);
    }
    IOLockLock(lock);
    if (!gBus.taken && gBus.map(0x0f100000ull, pianousb::sbuPins))
        gBus.take(sm8750tlmm::i2cTiming(sm8750i2c::kStandardModeNs));
    const int ret = gBus.taken ? sequence() : kErrNoDev;
    IOLockUnlock(lock);
    return ret;
}

int dioRouteAux(Aux aux)
{
    uint8_t en = 0;
    int ret = readByte(kDioSwitchEnable, &en);
    if (ret) return ret;
    if (en & kDioSbu) {
        ret = writeByte(kDioSwitchEnable, uint8_t(kDioDevice | kDioUsb));
        if (ret) return ret;
        IODelay(35);
    }
    const uint8_t sel = uint8_t(kDioSelUsb | (aux == Aux::reverse ? kDioSelSbuReverse : 0));
    ret = writeByte(kDioSwitchSelect, sel);
    if (ret) return ret;
    const uint8_t nextEn = uint8_t(kDioDevice | kDioUsb | (aux != Aux::off ? kDioSbu : 0));
    ret = writeByte(kDioSwitchEnable, nextEn);
    if (ret) return ret;
    if (aux != Aux::off) IODelay(15);
    return 0;
}

}  // namespace

int sm8750_usbss_state(Sm8750UsbssState *state)
{
    return run([=] {
        const int ret = readByte(kDioSwitchEnable, &state->enable);
        return ret ? ret : readByte(kDioSwitchSelect, &state->select);
    });
}

int sm8750_usbss_route_dpdm(bool)
{
    return run([] { return writeByte(kDioSwitchSelect, kDioSelUsb); });
}

int sm8750usbhost::routeSbu(Aux aux)
{
    return run([=] { return dioRouteAux(aux); });
}

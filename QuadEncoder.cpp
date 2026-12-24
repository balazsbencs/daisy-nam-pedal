#ifndef HOST_BUILD
#include "QuadEncoder.h"
#include "daisy_seed.h"

namespace pedal {

static const volatile uint32_t* gpio_idr_for_port(daisy::GPIOPort port)
{
    switch (port)
    {
        case daisy::PORTA: return &GPIOA->IDR;
        case daisy::PORTB: return &GPIOB->IDR;
        case daisy::PORTC: return &GPIOC->IDR;
        case daisy::PORTD: return &GPIOD->IDR;
        case daisy::PORTE: return &GPIOE->IDR;
        case daisy::PORTF: return &GPIOF->IDR;
        case daisy::PORTG: return &GPIOG->IDR;
        case daisy::PORTH: return &GPIOH->IDR;
        case daisy::PORTI: return &GPIOI->IDR;
        case daisy::PORTJ: return &GPIOJ->IDR;
        case daisy::PORTK: return &GPIOK->IDR;
        default:           return nullptr;
    }
}

void QuadEncoder::Init(daisy::Pin pin_a, daisy::Pin pin_b)
{
    daisy::GPIO::Config cfg;
    cfg.mode = daisy::GPIO::Mode::INPUT;
    cfg.pull = daisy::GPIO::Pull::PULLUP;
    cfg.pin  = pin_a;
    gpio_a_.Init(cfg);
    cfg.pin  = pin_b;
    gpio_b_.Init(cfg);
    idr_a_  = gpio_idr_for_port(pin_a.port);
    mask_a_ = pin_a.IsValid() ? (1u << pin_a.pin) : 0u;
    idr_b_  = gpio_idr_for_port(pin_b.port);
    mask_b_ = pin_b.IsValid() ? (1u << pin_b.pin) : 0u;
    ah_ = 0xFFu;
    bh_ = 0xFFu;
    accum_.store(0, std::memory_order_relaxed);
}

__attribute__((section(".itcmram_text")))
void QuadEncoder::PollIsr()
{
    uint8_t a = (idr_a_ && ((*idr_a_ & mask_a_) != 0u)) ? 1u : 0u;
    uint8_t b = (idr_b_ && ((*idr_b_ & mask_b_) != 0u)) ? 1u : 0u;
    int8_t d = quad_decode(ah_, bh_, a, b);
    if (d)
        accum_.fetch_add(d, std::memory_order_relaxed);
}

} // namespace pedal
#endif // HOST_BUILD

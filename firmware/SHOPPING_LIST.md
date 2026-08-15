# What to buy

Everything for the K₂U logger that goes on your 20 kW PV system and records for a month.

**Total: ¥1,375 ≈ $191**, plus your forwarder's shipping.

Buy it all in one week. Your agent consolidates everything into one parcel, so
mixing platforms costs nothing extra.

---

## Read this first — 5 things that go wrong

**1. Most "电源适配器" are DC. You need AC.**
A DC adapter powers the board up fine and makes every voltage reading meaningless.
Nothing warns you. Search `灌封变压器 220V转12V 3VA 交流输出` and check the spec
table says **交流输出**. Barrel jack or 直流 = wrong part.

**2. Fake memory cards are everywhere.**
A "32 GB" card that's really 4 GB logs for four days then corrupts. Buy from
闪迪旗舰店 or 三星旗舰店, and test it with H2testw before you trust a month to it.

**3. Don't buy no-name breakers or surge protectors.**
These stand between a fault and your house. 正泰 or 德力西 official stores only,
or buy them in Tashkent. Everything else can be cheap.

**4. The CT clamp must be SCT-013-**000**.**
Not -030. The -000 has no burden resistor inside, which is what lets the board
control the phase error. The -030 will give you worse readings.

**5. Lithium cells can't be air-freighted.**
Buy the UPS *module* online, the 18650 *cells* in Tashkent.

---

## 1. Elecrow — ¥215 (~$30)

Order from **elecrow.com**, or have your agent collect it in Shenzhen.

| Item | Qty |
|---|---|
| ATM90E32/36 Development Kit | 1 |

This is the brain — it measures the three voltages and their phase angles at the
same instant, which is the whole point. **It is not on Taobao or Pinduoduo.** The
DitroniX IPEM isn't either; it's a UK product. The identical kit on Tindie is $50
and has been out of stock since 2021, so Elecrow is the only real source.

---

## 2. Taobao — brand flagship stores only — ¥387

These are the parts where a bad one costs you the month, or your house.

| Item | Search | Qty | ¥ each |
|---|---|---|---|
| CT clamp 100 A | `YHDC旗舰店 SCT-013-000 电流互感器 100A` | 4 | 32 |
| SD card 32 GB, high endurance | `闪迪旗舰店 高耐久 监控内存卡 32G` | 2 | 52 |
| Breaker, 4-pole 6 A | `正泰旗舰店 微型断路器 4P C6 DZ47` | 1 | 45 |
| Fuse holders + fuses | `正泰旗舰店 RT18-32 熔断器底座 + 陶瓷保险丝 10x38 1A` | 1 set | 35 |
| Surge protector | `正泰旗舰店 浪涌保护器 4P 220V` | 1 | 75 |

- CT: must be **-000**, not -030. Buy 4 — three phases plus a spare.
- SD: **test with H2testw before use.** Buy 2.
- Breaker/SPD: 正泰 (Chint) or 德力西 (Delixi) official store, nothing else.

---

## 3. Taobao — general — ¥319

| Item | Search | Qty | ¥ each |
|---|---|---|---|
| **AC transformer 220→12 V** | `灌封变压器 220V转12V 3VA 交流输出` | 4 | 16 |
| Waterproof enclosure | `户外防水配电箱 IP65 300x200x120 透明盖` | 1 | 90 |
| DIN rail + terminals | `C45导轨 35mm + UK-4 导轨接线端子 + 挡板` | 1 set | 40 |
| Cable glands | `电缆防水接头 M20 M16 可开式 尼龙` | 1 set | 25 |
| Wire + ferrules + crimper | `RV多股软铜线 1.5平方 + 管型预绝缘端子 + 压线钳` | 1 set | 100 |

- **Transformer: check it says 交流输出.** This is trap #1. Buy 4 — one per phase
  plus a spare. Buy from a transformer shop, not a general reseller.
- Enclosure: 300×200×120 minimum. It has to hold three transformers, the board,
  the battery and all the DIN gear. Clear lid so you can read the display without
  opening it.
- Glands: get the **可开式** (split) type — the CT plug won't fit through a solid one.

---

## 4. LCSC / 立创商城 — ¥42

Only two lines, but worth it. Marketplace resistors labelled "precision" have no
actual tolerance specified. These do, and the burden resistor's tolerance goes
straight into your current measurement.

| Item | Search on lcsc.com | Qty | ¥ |
|---|---|---|---|
| Burden resistors | `22R 0.1% 金属膜电阻 0.5W` | 10 | 12 total |
| C0G caps + 1% resistors | `10nF C0G 1206` + `3.3k 1% 金属膜` | 1 set | 30 total |

Capacitors must be **C0G/NP0**, not X7R — X7R drifts badly with temperature.

---

## 5. Pinduoduo — ¥412

Everything here is commodity. If one arrives dead, use the spare — that's why
most quantities are 2.

| Item | Search | Qty | ¥ each |
|---|---|---|---|
| ESP32 board | `ESP32开发板 WROOM-32U 外置天线 38针` | 2 | 28 |
| Raspberry Pi Pico | `树莓派 Pico RP2040 开发板` | 2 | 25 |
| SD card module | `TF卡模块 SPI 单片机 SD卡模块` | 2 | 3 |
| Clock module | `DS3231 时钟模块 高精度 AT24C32` | 2 | 7 |
| CR2032 battery | `CR2032 纽扣电池` | 4 | 2 |
| Display | `0.96寸OLED显示屏 IIC 4针 SSD1306` | 2 | 10 |
| Battery backup module | `18650 UPS不间断电源模块 5V 升压 充放电` | 1 | 28 |
| USB power supply | `5V2A 电源适配器 USB` | 1 | 13 |
| Temperature probe | `DS18B20 防水温度传感器 探头 1米` | 3 | 8 |
| RS485 module | `MAX485模块 RS485转TTL 3.3V` | 3 | 4 |
| Antenna cable | `IPEX转SMA母头 射频延长线 15cm` | 2 | 6 |
| Antenna | `2.4G天线 SMA公头 全向 5dBi 防水` | 1 | 9 |
| 3.5 mm sockets + cable | `3.5mm音频插座 面板式 + 立体声插头 + 屏蔽线` | 1 set | 25 |
| Logic analyser | `逻辑分析仪 24M 8通道 USB` | 1 | 20 |
| USB-serial adapter | `CP2102 USB转TTL串口模块` | 2 | 10 |
| USB sound card | `USB外置声卡 免驱 3.5mm` | 1 | 15 |
| Resistor + capacitor kits | `电阻包 常用阻值 + 电容包 涤纶 瓷片` | 1 set | 40 |
| Perfboard, wires, USB cables | `万能板 + 排针排母 + 杜邦线 + Micro USB数据线` | 1 set | 40 |

- ESP32: must be **-32U or -32UE** (external antenna socket). The PCB-antenna
  version won't hold Wi-Fi inside a metal cabinet.
- Clock: **DS3231SN**, not DS3231M.
- RS485: get the **3.3 V** version.
- USB cables must be **data** cables. Charge-only cables are the classic reason a
  board "won't flash".

---

## 6. Buy in Tashkent

| Item | Why |
|---|---|
| 2 × 18650 cells (protected, 2500–3000 mAh) | Forwarders refuse lithium cells |

---

## What connects to what

The ESP32 talks to the metering board over 6 wires:

| ESP32 pin | Goes to |
|---|---|
| GPIO5 | CS |
| GPIO18 | SCK |
| GPIO19 | MISO |
| GPIO23 | MOSI |
| 3V3 | 3V3 |
| GND | GND |

Then:

- **SD card module** → same SPI wires, but CS goes to **GPIO17**
- **Clock + display** → GPIO21 (SDA) and GPIO22 (SCL), both share the same 2 wires
- **Temperature probes** → GPIO16, both on the same wire
- **Three transformers** → voltage inputs 1, 2, 3 on the metering board, and all
  three of their other wires joined together to **COM**
- **Three CT clamps** → the three 3.5 mm sockets

These pins are already in the firmware. Nothing to change.

---

## When it all arrives

1. **Test the SD cards** with H2testw. Ten minutes. Do this before anything else.
2. Plug the ESP32 in by USB alone and check your computer sees a serial port.
3. Wire the 6 SPI wires, flash the firmware, check numbers appear.
4. Build the Pico test signal generator and check the maths (`tools/pico_3phase_source.py`).
5. One transformer, one phase, real mains — calibrate the voltage.
6. **Zero the phase angles**: feed all three voltage inputs from the *same*
   transformer, note what the three angles read, put those numbers into
   `ANGLE_OFFSET[]`. Ten minutes, and it removes the biggest error in the whole
   instrument.
7. All three transformers, all three CTs. Now it's a real meter.
8. **Leave it running on your desk for 48 hours.** Check it logged 172,800 rows
   with no gaps. Pull the Wi-Fi, pull the power, check it recovers.
9. Only then install it on the PV board.

Full detail in [DEPLOYMENT.md](DEPLOYMENT.md).

---

## One thing to ask your forwarder

Most agents will photograph items before shipping. Ask them to photograph:

- the **transformer's spec plate** — you're checking it says AC output, not DC
- the **breaker's branding** — you're checking it's really 正泰/德力西

Those are the two mistakes that would otherwise cost you another 2–4 week cycle.

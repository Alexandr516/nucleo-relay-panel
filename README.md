# nucleo-relay-panel

Прошивка стенда «Пульт управления четырьмя нагрузками» на ARM Mbed OS.

## Платформа

- Плата: **NUCLEO-F401RE** (STM32F401RET6, Cortex-M4F, 84 МГц)
- Mbed OS 6 (ревизия зафиксирована в `mbed-os.lib`)
- Сборка: Mbed CLI 2 / Keil Studio Cloud (toolchain ARMC6 или GCC_ARM)

## Состав стенда

| Узел | Подключение | Назначение |
|------|-------------|------------|
| Кнопка `BUTTON1` | встроенная | переключение реле 1..4 по числу кликов за 1 с (5 кликов - сброс) |
| Реле 1..4 | D12, D9, D8, D11 | силовые нагрузки |
| 7-сегм. индикатор `QuadDisplay` | SPI: D4 (MOSI), D5 (MISO), D3 (SCK), D6 (CS) | вывод состояния `P<N> <0/1>`, анимации «змейка» / «бегущий огонь» |
| ИК-датчики приближения | D5, D7 | жесты «ладонь» - парное управление реле |
| UART (VCP ST-Link) | USBTX/USBRX, 115200 бод | командный протокол с ПК |

Пин `D5` используется одновременно как `MISO` для SPI-дисплея и как вход первого ИК-датчика. На реальном стенде MISO к дисплею не подключен (вывод только на передачу), поэтому D5 свободен под ИК-датчик.

## Команды UART

| Команда | Действие |
|---------|----------|
| `k1 0/1` … `k4 0/1` | установить реле 1..4 в 0/1 |
| `k0 0/1` | установить все реле сразу |
| `r1` / `r0` | вкл/выкл анимацию «змейка» |
| `f1` / `f0` | вкл/выкл анимацию «бегущий огонь» |
| `s` / `S` | запрос статуса (датчики + все реле) |

## Структура

```
nucleo-relay-panel/
├── main.cpp              основная программа
├── CMakeLists.txt        конфиг Mbed CLI 2
├── mbed-os.lib           ссылка на ревизию mbed-os
├── QuadDisplayMy.lib     ссылка на драйвер дисплея
├── QuadDisplayMy/        локальные исходники драйвера
└── docs/
    ├── flowchart_main.gv         блок-схема главного цикла (ГОСТ 19.701-90)
    ├── flowchart_main.png        рендер
    ├── flowchart_palm.gv         автомат жестов
    ├── flowchart_palm.png        рендер
    └── simple/
        ├── flowchart_simple.gv   обзорная схема
        └── flowchart_simple.png  рендер
```

## Импорт в Keil Studio Cloud

1. Открыть [studio.keil.arm.com](https://studio.keil.arm.com).
2. **File -> Import -> Import from URL** -> вставить URL этого GitHub-репозитория.
3. Дождаться окончания клонирования и `mbed deploy` (подтягивает mbed-os и драйвер).
4. Выбрать целевую плату **NUCLEO-F401RE**.
5. **Build & Run**.

## Локальная сборка

```bash
mbed deploy
mbed-tools compile -m NUCLEO_F401RE -t GCC_ARM
```

## Рендер блок-схем

```bash
cd docs
dot -Tpng -Gdpi=150 flowchart_main.gv -o flowchart_main.png
dot -Tpng -Gdpi=150 flowchart_palm.gv -o flowchart_palm.png
dot -Tpng -Gdpi=150 simple/flowchart_simple.gv -o simple/flowchart_simple.png
```

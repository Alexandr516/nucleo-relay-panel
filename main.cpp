/* mbed Microcontroller Library
 * Copyright (c) 2019 ARM Limited
 * SPDX-License-Identifier: Apache-2.0
 */

/* Учебный стенд «Пульт управления четырьмя нагрузками».
 * Платформа: ARM Mbed OS, плата Nucleo (Arduino-pinout).
 *
 * Функции стенда:
 *   1. Кнопка BUTTON1 с подсчётом кликов за 1 с - переключает реле 1..4
 *      или сбрасывает все (5 кликов).
 *   2. Четыре реле relay1..relay4 - силовые нагрузки.
 *   3. Семисегментный 4-разрядный индикатор QuadDisplay по SPI - отображает
 *      состояние "P<N> <0/1>" и анимации "бегущая палочка / змейка".
 *   4. Два ИК-датчика приближения (жесты «ладонь») - парное управление реле.
 *   5. UART 115200 бод - командный протокол от ПК
 *      (k<N><0/1>, r1/r0, f1/f0, s).
 */

#include "mbed.h"
#include "QuadDisplay2.h"

/* ============================================================================
 *                              Константы
 * ============================================================================ */

/* Главный тик индикации и анимаций (период мигания LED1) */
#define BLINKING_RATE       300ms

/* Антидребезг кнопки и датчиков */
#define BTN_DEBOUNCE_MS      30ms
#define PROX_DEBOUNCE_MS     30ms

/* Окно подсчёта кликов кнопки */
#define CLICK_WINDOW_MS    1000ms

/* Межсимвольный таймаут UART — "кадр закончен" после тишины на линии */
#define UART_IFT_MS          10ms

/* Размер кольцевого буфера приёма UART */
static const int BUFFER_SIZE = 255;

/* ============================================================================
 *                              Типы данных
 * ============================================================================ */

/* Состояние приёмника UART с ПК.
 * in — указатель записи (модифицируется в ISR → volatile).
 * len — длина принятого кадра (фиксируется в main по таймауту тишины).
 * buffer — принятые байты, завершаются '\0' в main перед разбором. */
typedef struct {
    volatile uint8_t in;
    uint8_t          answer;
    int              len;
    char             buffer[BUFFER_SIZE];
} RxPc;

/* ============================================================================
 *                              Прототипы
 * ============================================================================ */

/* --- Инициализация и обработка событий в main --- */
void Ini();
void HowManyClicks();
void RunningSnake();
void RunningStick();        /* альтернативный вариант анимации — не вызывается */
void RunningFire();
void indication();
void PalmActions();
void PcDataProcessing();
uint8_t execute(char *buffer);
void Response(uint8_t answer, char *tbuff);

/* --- ISR кнопки --- */
void button1_onpressed_cb();
void button1_enabled_cb();
void button_frame_timeout_isr();

/* --- ISR индикации --- */
void IndTicker_isr();
void IndTickerFast_isr();   /* задумывался для плавной змейки — не используется */

/* --- ISR ИК-датчиков --- */
void proximity1_0_isr();
void proximity1_1_isr();
void proximity2_0_isr();
void proximity2_1_isr();
void prox1_enabled_isr();
void prox2_enabled_isr();

/* --- ISR UART --- */
void Rx_interrupt();
void Pc_ift_isr();

/* ============================================================================
 *                         Интерфейс (привязка к пинам)
 * ============================================================================ */

DigitalOut   led1(LED1);
InterruptIn  button1(BUTTON1);

/* SPI к дисплею QuadDisplay: MOSI=D4, MISO=D5, SCK=D3.
 * На реальном стенде MISO к дисплею не подключен (вывод только на передачу),
 * поэтому D5 свободен под proximity1 (см. ниже). */
SPI             spi(D4, D5, D3);
QuadDisplayMy   display(&spi, D6);          /* CS - D6 */

UnbufferedSerial pc(USBTX, USBRX);          /* VCP ST-Link, 115200 бод */

/* Четыре силовых реле */
DigitalOut   relay1(D12);
DigitalOut   relay2(D9);
DigitalOut   relay3(D8);
DigitalOut   relay4(D11);

/* ИК-датчики приближения (жесты) */
InterruptIn  proximity1(D5);                /* MISO не используется, D5 свободен */
InterruptIn  proximity2(D7);

/* ============================================================================
 *                              Таймеры
 * ============================================================================ */

Timeout  button1_timeout;           /* антидребезг кнопки */
Timeout  button_frame_timeout;      /* окно подсчёта кликов 1 с */
Ticker   IndTicker;                 /* главный тик 300 мс */
Ticker   IndTickerFast;             /* быстрый тик — не используется */
Timeout  prox1_timeout;             /* антидребезг датчика 1 */
Timeout  prox2_timeout;             /* антидребезг датчика 2 */
Timeout  Pc_ift;                    /* межсимвольный таймаут UART */

/* ============================================================================
 *                          Глобальные переменные
 * ============================================================================ */

/* --- кнопка --- */
volatile bool button1_pressed = false;   /* резерв (в текущей логике не используется) */
volatile bool button1_enabled = true;    /* разрешение нового нажатия (антидребезг) */
uint8_t       button_cnt;                /* счётчик кликов в текущем окне */
uint8_t       button_event;              /* "пакет" кликов для main (0 — пусто) */
uint8_t       button_cnt_event;          /* сигнал indication() обновить дисплей */

/* --- анимации --- */
uint8_t       RunningStickEn;            /* разрешение "палочка/змейка" */
uint8_t       RunningStickCnt;           /* фаза 0..12 */
uint8_t       RunningFireEn;             /* разрешение "бегущий огонь" */
uint8_t       RunningFireCnt;            /* фаза 0..4 */
uint8_t       text[4];                   /* буфер сегментов дисплея (основной) */
uint8_t       text1[4];                  /* второй буфер для чередования кадров змейки */
uint8_t       text_switch;               /* переключатель text <-> text1 */

/* --- UART --- */
RxPc          rxpc;
char          tx_buffer[128];
uint8_t       Rx_event;                  /* флаг "кадр принят" */

/* --- ИК-датчики --- */
uint8_t       prox1;                     /* логическое состояние (после антидребезга) */
uint8_t       prox2;
uint8_t       prox1_event;               /* конечный автомат: 0,1,2,3,4 */
uint8_t       prox2_event;
uint8_t       action_event;              /* индикатор "жест отработан" */

/* ============================================================================
 *                              Главная функция
 * ============================================================================ */

int main()
{
    Ini();

    while (1) {
        HowManyClicks();    /* обработать накопленные клики кнопки */
        RunningSnake();     /* очередной кадр анимации на индикаторе */
        RunningFire();      /* очередной кадр "бегущего огня" на реле */
        indication();       /* обновить индикацию "P<N> <0/1>" */
        PalmActions();      /* обработать событие жеста */

        /* Готовность UART-кадра (флаг взведён после UART_IFT_MS тишины) */
        if (Rx_event) {
            rxpc.buffer[rxpc.in] = 0;       /* завершить строку нулём */
            rxpc.len = rxpc.in;             /* зафиксировать длину */
            rxpc.in = 0;                    /* сбросить указатель ISR */
            PcDataProcessing();             /* разобрать и исполнить */
            Rx_event = 0;                   /* разрешить приём следующего */
        }
    }
}

/* ============================================================================
 *                              Инициализация
 * ============================================================================ */

void Ini()
{
    button1_pressed = false;
    button1_enabled = true;

    /* Кнопка — прерывание по спаду (активный уровень — низкий) */
    button1.fall(callback(button1_onpressed_cb));

    /* Главный тик: мигание LED1 + продвижение фаз анимаций */
    IndTicker.attach(&IndTicker_isr, BLINKING_RATE);
    display.displayDigits((uint8_t *)"5051");   /* заставка */

    /* Начальное состояние счётчиков кликов */
    button_cnt       = 0;
    button_cnt_event = 0;
    button_event     = 0;

    /* Анимации выключены */
    RunningStickEn  = 0;
    RunningStickCnt = 0;
    RunningFireEn   = 0;
    RunningFireCnt  = 0;
    text_switch     = 0;
    /* IndTickerFast.attach(&IndTickerFast_isr, 30ms);  — задумывался для змейки */

    /* Все реле выключены при старте */
    relay1 = relay2 = relay3 = relay4 = 0;

    /* ИК-датчики — прерывания по обоим фронтам */
    proximity1.rise(callback(proximity1_1_isr));
    proximity1.fall(callback(proximity1_0_isr));
    proximity2.fall(callback(proximity2_0_isr));
    proximity2.rise(callback(proximity2_1_isr));

    prox1        = 1;       /* в покое датчик даёт 1 (нет объекта) */
    prox2        = 1;
    prox1_event  = 0;
    prox2_event  = 0;
    action_event = 0;

    /* UART 115200, приём по прерыванию */
    pc.baud(115200);
    pc.attach(&Rx_interrupt, SerialBase::RxIrq);
    Rx_event = 0;
}

/* ============================================================================
 *                   Диспетчеризация событий кнопки
 * ============================================================================ */

/* button_event формируется по таймауту 1 с после последнего нажатия.
 * Сбрасывается в 0 после однократной обработки. */
void HowManyClicks()
{
    if (!button_event) {
        return;
    }

    switch (button_event) {
        case 1:
            RunningStickEn = 0;         /* 1 клик — выключить анимацию, переключить реле 1 */
            relay1 = !relay1;
            break;
        case 2:
            RunningStickEn = 1;         /* 2 клика — включить анимацию и переключить реле 2 */
            relay2 = !relay2;
            break;
        case 3:
            relay3 = !relay3;
            break;
        case 4:
            relay4 = !relay4;
            break;
        case 5:
            relay1 = relay2 = relay3 = relay4 = 0;  /* аварийный сброс */
            break;
        default:
            break;
    }
    button_event = 0;
}

/* ============================================================================
 *                            Анимации дисплея
 * ============================================================================ */

/* Анимация "одиночная палочка" - обегает периметр 4-разрядного индикатора.
 * Фаза RunningStickCnt (0..12) продвигается в IndTicker_isr.
 * Альтернативный вариант анимации, в main() не вызывается. */
void RunningStick()
{
    if (!RunningStickEn) {
        return;
    }

    switch (RunningStickCnt) {
        case 0:  text[0] = text[1] = text[2] = text[3] = 0; break;
        case 1:  text[0] = 6;                                break;
        case 2:  text[0] = 7;                                break;
        case 3:  text[0] = 8;                                break;
        case 4:  text[0] = 0; text[1] = 3;                   break;
        case 5:  text[1] = 8;                                break;
        case 6:  text[1] = 7;                                break;
        case 7:  text[1] = 0; text[2] = 6;                   break;
        case 8:  text[2] = 7;                                break;
        case 9:  text[2] = 8;                                break;
        case 10: text[2] = 0; text[3] = 3;                   break;
        case 11: text[3] = 8;                                break;
        case 12: text[3] = 7;                                break;
    }
    display.displayDigits(text);
}

/* Анимация "змейка" - две палочки, чередующиеся через text_switch.
 * Переключение происходит на каждом проходе главного цикла. */
void RunningSnake()
{
    if (!RunningStickEn) {
        return;
    }

    switch (RunningStickCnt) {
        case 0:
            text[0]  = text[1]  = text[2]  = text[3]  = 0;
            text1[0] = text1[1] = text1[2] = text1[3] = 0;
            break;
        case 1:  text[0] = 6; text1[0] = 7;                    break;
        case 2:  text[0] = 7; text1[0] = 8;                    break;
        case 3:  text[0] = 8; text1[0] = 0; text1[1] = 3;      break;
        case 4:  text[0] = 0; text1[1] = 3; text[1]  = 8;      break;
        case 5:  text1[1] = 8; text[1] = 7;                    break;
        case 6:  text1[1] = 7; text[1] = 0; text[2]  = 6;      break;
        case 7:  text1[1] = 0; text[2] = 7; text1[2] = 6;      break;
        case 8:  text[2]  = 8; text1[2] = 7;                   break;
        case 9:  text1[2] = 8; text[2] = 0; text[3]  = 3;      break;
        case 10: text1[2] = 0; text[3] = 8; text1[3] = 3;      break;
        case 11: text1[3] = 8; text[3] = 7;                    break;
        case 12: text[3]  = 7; text1[3] = 0;                   break;
    }

    if (text_switch) {
        text_switch = 0;
        display.displayDigits(text1);
    } else {
        text_switch = 1;
        display.displayDigits(text);
    }
}

/* Анимация "бегущий огонь" на реле (relay1 → 2 → 3 → 4 → 1 ...).
 * Фаза RunningFireCnt (0..4) продвигается в IndTicker_isr каждые 300 мс. */
void RunningFire()
{
    if (!RunningFireEn) {
        return;
    }

    switch (RunningFireCnt) {
        case 0: relay1 = 1; relay2 = 0; relay3 = 0; relay4 = 0; break;
        case 1: relay1 = 0; relay2 = 1; relay3 = 0; relay4 = 0; break;
        case 2: relay1 = 0; relay2 = 0; relay3 = 1; relay4 = 0; break;
        case 3: relay1 = 0; relay2 = 0; relay3 = 0; relay4 = 1; break;
        default:                                                break;
    }
}

/* ============================================================================
 *                          Индикация состояния реле
 * ============================================================================ */

/* Вывод "P<N> <0/1>" на семисегментник.
 * Триггерится флагом button_cnt_event, взводимым в ISR кнопки.
 * Локальный char text[5] специально затеняет глобальный uint8_t text[4]. */
void indication()
{
    char text[5];

    if (!button_cnt_event) {
        return;
    }
    button_cnt_event = 0;

    sprintf(text, "P%1d  ", button_cnt);
    text[2] = 3;    /* код пустого символа-разделителя */
    text[3] = 3;

    switch (button_cnt) {
        case 1:
            text[2] = 2;
            text[3] = relay1 ? '1' : '0';
            break;
        case 2:
            text[2] = 2;
            text[3] = relay2 ? '1' : '0';
            break;
        case 3:
            text[2] = 2;
            text[3] = relay3 ? '1' : '0';
            break;
        case 4:
            text[2] = 2;
            text[3] = relay4 ? '1' : '0';
            break;
        case 5:
            /* Сброс — заполнить дисплей прочерками (код 5) */
            for (int i = 0; i < 4; i++) {
                text[i] = 5;
            }
            break;
        default:
            break;
    }
    display.displayDigits((uint8_t *)text);
}

/* ============================================================================
 *                         Обработка жестов в main
 * ============================================================================ */

/* Состояние prox<N>_event == 2 означает: "ладонь подтверждена антидребезгом,
 * находится над датчиком". Main переводит автомат в 3 (блокировка повторной
 * сработки до ухода ладони) и инвертирует соответствующую пару реле. */
void PalmActions()
{
    if (prox1_event == 2) {
        prox1_event = 3;
        if (relay1 == 0) {
            relay1 = 1;
            relay2 = 1;
        } else {
            relay1 = 0;
            relay2 = 0;
        }
        action_event = 1;
    }

    if (prox2_event == 2) {
        prox2_event = 3;
        if (relay3 == 0) {
            relay3 = 1;
            relay4 = 1;
        } else {
            relay3 = 0;
            relay4 = 0;
        }
        action_event = 1;
        prox2_timeout.attach(callback(prox1_enabled_isr), 1000ms);
    }
}

/* ============================================================================
 *                      UART: разбор и исполнение команд
 * ============================================================================ */

/* Первый байт кадра — код команды или режима. */
void PcDataProcessing()
{
    switch (rxpc.buffer[0]) {
        case 'P':               /* wifi sleep (зарезервировано) */
        case 'p':
            break;
        case 'W':               /* wifi wake up (зарезервировано) */
        case 'w':
            break;
        case 'A':               /* AT-команды (зарезервировано) */
            break;
        default:
            rxpc.answer = execute(rxpc.buffer);
            if (rxpc.answer == 0) {
                pc.write(rxpc.buffer, rxpc.len);            /* эхо команды */
            } else {
                Response(rxpc.answer, tx_buffer);
                pc.write(tx_buffer, strlen(tx_buffer));     /* статус-ответ */
            }
            break;
    }
}

/* Исполнение команды. Возвращает код ответа для Response():
 *   0 — ответа нет (эхо команды),
 *   1 — статус-ответ.
 * Поддерживаемые команды:
 *   k1 0/1, k2 0/1, k3 0/1, k4 0/1, k0 0/1 — установить реле в 0/1 (k0 — все сразу)
 *   r1 / r0 — вкл/выкл анимацию "змейка"
 *   f1 / f0 — вкл/выкл "бегущий огонь"
 *   s / S   — запрос статуса */
uint8_t execute(char *buffer)
{
    char    *endptr;
    uint8_t  answer = 0;

    switch (buffer[0]) {
        case 'k':
            endptr = strstr(buffer, "k1");
            if (endptr != NULL) {
                endptr += 2;
                relay1 = (endptr[0] == '1') ? 1 : 0;
            }
            endptr = strstr(buffer, "k2");
            if (endptr != NULL) {
                endptr += 2;
                relay2 = (endptr[0] == '1') ? 1 : 0;
            }
            endptr = strstr(buffer, "k3");
            if (endptr != NULL) {
                endptr += 2;
                relay3 = (endptr[0] == '1') ? 1 : 0;
            }
            endptr = strstr(buffer, "k4");
            if (endptr != NULL) {
                endptr += 2;
                relay4 = (endptr[0] == '1') ? 1 : 0;
            }
            endptr = strstr(buffer, "k0");
            if (endptr != NULL) {
                endptr += 2;
                if (endptr[0] == '1') {
                    relay1 = relay2 = relay3 = relay4 = 1;
                } else {
                    relay1 = relay2 = relay3 = relay4 = 0;
                }
            }
            break;

        case 'S':
        case 's':
            answer = 1;                                     /* → Response() case 1 */
            break;

        case 'r':
            if (buffer[1] == '1') {
                RunningStickEn  = 1;
                RunningStickCnt = 0;
            } else {
                RunningStickEn  = 0;
            }
            break;

        case 'f':
            RunningFireEn = (buffer[1] == '1') ? 1 : 0;
            break;

        default:
            break;
    }
    return answer;
}

/* Формирование строки ответа по коду answer. */
void Response(uint8_t answer, char *tbuff)
{
    switch (answer) {
        case 1:
            /* Статус: состояние датчиков + всех реле */
            sprintf(tbuff, "P1=%1d P2=%1d L1...L4=%1d %1d %1d %1d\r\n",
                    prox1, prox2,
                    relay1 ? 1 : 0, relay2 ? 1 : 0,
                    relay3 ? 1 : 0, relay4 ? 1 : 0);
            break;
        case 2:
        case 3:
        case 4:
        default:
            break;
    }
}

/* ============================================================================
 *                     ISR — Обработчики прерываний
 * ============================================================================ */

/* Нажатие кнопки */
void button1_onpressed_cb()
{
    if (!button1_enabled) {
        return;
    }
    button1_enabled  = false;               /* блокировка на время дребезга */
    button1_pressed  = true;
    button_cnt++;                           /* счётчик кликов в окне */
    button_cnt_event = 1;                   /* сигнал indication() */

    /* Перезапустить окно подсчёта — ждём новых кликов ещё 1 с */
    button_frame_timeout.detach();
    button_frame_timeout.attach(button_frame_timeout_isr, CLICK_WINDOW_MS);

    /* Окно антидребезга */
    button1_timeout.attach(callback(button1_enabled_cb), BTN_DEBOUNCE_MS);
}

/* Конец антидребезга — разрешить следующее нажатие */
void button1_enabled_cb()
{
    button1_enabled = true;
}

/* Окно подсчёта кликов закрыто — зафиксировать "пакет" для main */
void button_frame_timeout_isr()
{
    button_event = button_cnt;
    button_cnt   = 0;
}

/* Главный тик 300 мс: мигание LED1 + продвижение фаз анимаций */
void IndTicker_isr()
{
    led1 = !led1;

    if (RunningStickEn) {
        RunningStickCnt = (RunningStickCnt == 12) ? 0 : RunningStickCnt + 1;
    }
    if (RunningFireEn) {
        RunningFireCnt = (RunningFireCnt == 4) ? 0 : RunningFireCnt + 1;
    }
}

/* Быстрый тик — задумывался для плавной змейки, не используется */
void IndTickerFast_isr()
{
    text_switch = !text_switch;
}

/* ---------------------------------------------------------------------------
 *  Конечные автоматы ИК-датчиков (ладонь).
 *  Состояния prox<N>_event:
 *    0 — покой
 *    1 — ожидание окончания антидребезга (ладонь появилась)
 *    2 — подтверждено: ладонь над датчиком (main выполнит действие)
 *    3 — действие выполнено, ждём убытия ладони
 *    4 — ожидание окончания антидребезга (ладонь убрана)
 * --------------------------------------------------------------------------- */

void proximity1_0_isr()
{
    if (prox1_event == 0) {
        prox1_event = 1;
    } else {
        prox1_timeout.detach();             /* защита от дребезга фронтов */
    }
    prox1_timeout.attach(callback(prox1_enabled_isr), PROX_DEBOUNCE_MS);
}

void proximity1_1_isr()
{
    if (prox1_event == 3) {
        prox1_event = 4;
    } else {
        prox1_timeout.detach();
    }
    prox1_timeout.attach(callback(prox1_enabled_isr), PROX_DEBOUNCE_MS);
}

void proximity2_0_isr()
{
    if (prox2_event == 0) {
        prox2_event = 1;
    } else {
        prox2_timeout.detach();
    }
    prox2_timeout.attach(callback(prox2_enabled_isr), PROX_DEBOUNCE_MS);
}

void proximity2_1_isr()
{
    if (prox2_event == 4) {
        prox2_event = 0;
    } else {
        prox2_timeout.detach();
    }
    prox2_timeout.attach(callback(prox2_enabled_isr), PROX_DEBOUNCE_MS);
}

/* Конец антидребезга — подтверждение состояния по текущему уровню пина */
void prox1_enabled_isr()
{
    if (prox1_event == 1) {
        if (proximity1 == 0) {
            prox1_event = 2;                /* ладонь подтверждена */
            prox1 = 0;
        }
    } else if (prox1_event == 4) {
        if (proximity1 == 1) {
            prox1_event = 0;                /* ладонь убрана — автомат в покое */
            prox1 = 1;
        }
    }
}

void prox2_enabled_isr()
{
    if (prox2_event == 1) {
        if (proximity2 == 0) {
            prox2_event = 2;
            prox2 = 0;
        }
    } else if (prox2_event == 4) {
        if (proximity2 == 1) {
            prox2_event = 0;
            prox2 = 1;
        }
    }
}

/* --- UART --- */

/* Межсимвольный таймаут — "линия молчит 10 мс, кадр завершён" */
void Pc_ift_isr()
{
    Rx_event = 1;
}

/* Приём одного байта в кольцевой буфер, перезапуск таймаута тишины.
 * Приём замораживается пока main не сбросит Rx_event. */
void Rx_interrupt()
{
    char c;
    if (pc.read(&c, 1) != 1) {
        return;
    }
    rxpc.buffer[rxpc.in] = c;
    Pc_ift.attach(Pc_ift_isr, UART_IFT_MS);
    if (Rx_event == 0 && rxpc.in < (BUFFER_SIZE - 1)) {
        rxpc.in++;
    }
}

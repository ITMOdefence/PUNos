## Описание

Получение и публикация данных GNSS и магнитометра.

## Имя сервиса

| Поле | Значение |
| --- | --- |
| Идентификатор | locationserv |
| Исполняемый файл | locationserv |
| Владелец запуска | initserv |
| IPC endpoint | /run/punos/locationserv.sock |
| Версия протокола | 1 |

## Ответственность и границы

Сервис принимает GGA и PMAG через TCP, хранит последние
измерения и публикует их через IPC.

Калибровка датчиков и управление оборудованием выполняются
вне сервиса.

## Зависимости

| Зависимость | Использование |
| --- | --- |
| special/gps | TCP-приёмник, разбор GGA |
| special/direction | Разбор PMAG |
| special/ipc | IPC-соединения |
| special/log | Логирование |
| libeventloop | Обработка событий |
| libtime | Монотонное время, таймауты |
| libmem | Управление памятью |
| libcore | Типы и ошибки |

## Жизненный цикл

При запуске создаются IPC endpoint, TCP-приёмник
и event loop.

При отключении TCP-источника измерения сбрасываются,
приёмник ожидает нового подключения.

При остановке закрываются сокеты и освобождаются
ресурсы клиентов и event loop.

После перезапуска сервиса клиенты должны подключиться
и оформить подписки заново.

## Владение ресурсами

Сервис владеет GpsReceiver, IPC-сервером, клиентскими
соединениями, подписками и последними измерениями.
Дескрипторы и внутренние буферы клиентам не передаются.

## IPC-контракт

### Клиенты и доступ

Внутренний Unix endpoint. Отдельная прикладная
авторизация клиентов не реализована.

### Операции

Все многобайтовые поля кодируются в little-endian.
ErrorCode передаётся как u32.

| ID | Сообщение | Payload |
| --- | --- | --- |
| 1 | LOC_GET_FIX | Пустой |
| 2 | LOC_GET_FIX_RESULT | u32 error, GPS snapshot |
| 3 | LOC_SUBSCRIBE | u16 protocol_version |
| 4 | LOC_SUBSCRIBE_RESULT | u32 error |
| 5 | LOC_UNSUBSCRIBE | Пустой |
| 6 | LOC_UNSUBSCRIBE_RESULT | u32 error |
| 10 | LOC_GET_DIRECTION | Пустой |
| 11 | LOC_GET_DIRECTION_RESULT | u32 error, Direction snapshot |
| 12 | LOC_SUBSCRIBE_DIRECTION | u16 protocol_version |
| 13 | LOC_SUBSCRIBE_DIRECTION_RESULT | u32 error |
| 14 | LOC_UNSUBSCRIBE_DIRECTION | Пустой |
| 15 | LOC_UNSUBSCRIBE_DIRECTION_RESULT | u32 error |

### События

| ID | Сообщение | Payload |
| --- | --- | --- |
| 7 | LOC_UPDATE | GPS snapshot |
| 8 | LOC_FIX_LOST | GPS snapshot |
| 16 | LOC_DIRECTION_UPDATE | Direction snapshot |
| 17 | LOC_DIRECTION_LOST | Direction snapshot |

LOC_ERROR (9) используется для ошибок протокола.

### Состояния измерений

| Значение | Состояние |
| --- | --- |
| 0 | DISCONNECTED |
| 1 | NO_FIX / NO_DATA |
| 2 | VALID |

### GPS snapshot

Размер: 26 байт.

| Поле | Тип | Смещение |
| --- | --- | --- |
| state | u8 | 0 |
| has_altitude | u8 | 1 |
| timestamp_ms | u64 | 2 |
| latitude_e7 | i32 | 10 |
| longitude_e7 | i32 | 14 |
| altitude_mm | i32 | 18 |
| satellites | u32 | 22 |

Широта и долгота передаются в градусах * 10^7.
Высота передаётся в миллиметрах.

LOC_GET_FIX_RESULT: 30 байт.

### Direction snapshot

Размер: 25 байт.

| Поле | Тип | Смещение |
| --- | --- | --- |
| state | u8 | 0 |
| timestamp_ms | u64 | 1 |
| magnetic_x | i32 | 9 |
| magnetic_y | i32 | 13 |
| magnetic_z | i32 | 17 |
| heading_cdeg | u32 | 21 |

heading_cdeg — направление в сотых долях градуса.
Магнитные оси содержат необработанные показания датчика.

LOC_GET_DIRECTION_RESULT: 29 байт.

## Контракты

1. Поддерживается версия протокола 1.
2. Подписки GPS и направления независимы.
3. После успешной подписки отправляется текущий snapshot.
4. Повторная подписка и отписка без подписки возвращают
   CORE_INVALID_STATE.
5. Таймаут актуальности каждого измерения — 3000 мс.
6. timestamp_ms содержит монотонное время приёма измерения.
7. В состоянии, отличном от VALID, поля измерения обнуляются.
8. При отключении IPC-клиента его подписки удаляются.
9. При переполнении очереди клиента его соединение закрывается.

## Потоковая модель

Один event loop обслуживает TCP, IPC и таймер.
Сетевые сокеты неблокирующие.
Период проверки актуальности измерений — 250 мс.

## Конфигурация

- TCP-порт: 9000.
- Максимальное количество IPC-клиентов: 32.
- Одно активное TCP-подключение.
- Тестовый реестр: System/gps-test/platform_registry.json.

## Ошибки

| ErrorCode | Условие |
| --- | --- |
| CORE_INVALID_ARGUMENT | Некорректный payload или неизвестный тип сообщения |
| CORE_INVALID_STATE | Недопустимая операция |
| CORE_UNSUPPORTED | Неподдерживаемая версия протокола |

## Ограничения версии

TCP-приёмник и PMAG являются частью прототипа.
Прямое подключение USB не реализовано.
Точность координат и направления не подтверждена.
История измерений не сохраняется.

Сборка и тестирование:
[System/gps-test/README.md](../../../System/gps-test/README.md).

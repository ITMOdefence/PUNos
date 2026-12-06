# locationserv: сборка и тестирование

## Сборка

Зависимости и подготовка ядра описаны в
[System/start-guide.md](../start-guide.md).

Команды выполняются из корня репозитория.

```sh
./System/scripts/prepare-kernel.sh
JOBS=4 ./System/scripts/build-kernel.sh

make -C System/SpecialLibs/gpslib check
make -C System/SpecialLibs/directionlib check
make -C System/SystemServices/locationserv check
make -C System/SystemServices/locationserv build/location_probe

mkdir -p System/SystemServices/location_probe/build
cp System/SystemServices/locationserv/build/location_probe \
   System/SystemServices/location_probe/build/location_probe

PUNOS_REGISTRY="$PWD/System/gps-test/platform_registry.json" \
./System/scripts/build-initramfs.sh
```

## Запуск

```sh
PUNOS_HOST_PORT=19000 \
PUNOS_GUEST_PORT=9000 \
PUNOS_HOST_ADDRESS=127.0.0.1 \
./System/scripts/run-qemu-initramfs.sh
```

## Тестирование без оборудования

В отдельном терминале:

```sh
python3 System/gps-test/simulate_location.py
```

Симулятор передаёт GGA и PMAG через TCP.
Интервал обновления по умолчанию — 1 с.
Результат выводится клиентом location_probe в консоль QEMU.

## IPC

Endpoint: `/run/punos/locationserv.sock`.

- Координаты: `LOC_GET_FIX`, `LOC_SUBSCRIBE`.
- Направление: `LOC_GET_DIRECTION`, `LOC_SUBSCRIBE_DIRECTION`.

[Спецификация IPC](../../DevDoc/SystemServices/abilities/locationserv.md).

[Пример клиента](../SystemServices/locationserv/tests/location_probe.c).

## ESP32

Прошивка: [kombo.ino](esp32/kombo/kombo.ino).

| M10FLY | ESP32 |
| --- | --- |
| TX | GPIO16 (RX2) |
| SDA | GPIO21 |
| SCL | GPIO22 |
| GND | GND |

UART: 115200, 8N1. I2C: 100 кГц, адрес 0x0D.
Напряжение питания проверить по спецификации модуля.

## TCP-мост

На хосте из каталога System/gps-test/bridge:

```sh
python -m pip install -r requirements.txt
python gnss_tcp_bridge.py --port COM3
```

COM3 заменить на фактический последовательный порт.
Перед запуском закрыть Serial Monitor.

Мост и симулятор одновременно не запускать.

## Ограничения

- Точность GPS не подтверждена.
- Калибровка магнитометра предварительная.
- Компенсация наклона отсутствует.
- USB passthrough не реализован.
- Интеграция с GVM не проверена.

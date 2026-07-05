# SSBot — Nintendo Switch Screenshot Bot

![Screenshot](screenshot.jpg)

Send screenshots from your Nintendo Switch to Telegram directly — no PC needed.

## Features
- Browse screenshots from `emuMMC/RAW1/Nintendo/Album/` with SDL2 GUI
- **A** — send selected screenshot to Telegram (with optional caption)
- **Y** — fullscreen preview
- **D-Pad** — navigation
- **B** — refresh list
- **PLUS** — exit
- Lazy loading — only loads visible images
- Supports JPEG, PNG, BMP
- Custom chat ID per session (saved for reuse)

## Installation
1. Copy `ssbot.nro` to `sdmc:/switch/telegram-bot/`
2. Create `sdmc:/switch/telegram-bot/config.txt`:
   ```
   bot_token=1234567890:ABCdefGHIjklmNOPqrstUVwxyz
   chat_id=123456789
   ```
3. Launch via hbmenu

## Build
Requirements: devkitPro with devkitA64, libnx, portlibs.

```bash
git clone https://github.com/fungalspores/SSBot
cd SSBot
docker run --rm -v $PWD:/project devkitpro/devkita64 bash /project/build.sh
```

## Credits
- **Developer:** Telegram: @fspores
- Uses SDL2, libcurl, libturbojpeg
- Inspired by [switch-examples](https://github.com/switchbrew/switch-examples)

---

# SSBot — Бот для отправки скриншотов с Nintendo Switch в Telegram

![Скриншот](screenshot.jpg)

Отправляйте скриншоты прямо с Nintendo Switch в Telegram без компьютера.

## Возможности
- Просмотр скриншотов из `emuMMC/RAW1/Nintendo/Album/` через SDL2 GUI
- **A** — отправить выбранный скриншот в Telegram (с опциональной подписью)
- **Y** — предпросмотр на весь экран
- **D-Pad** — навигация
- **B** — обновить список
- **PLUS** — выход
- Ленивая загрузка — грузит только видимые изображения
- Поддерживает JPEG, PNG, BMP
- Выбор chat_id, сохранение последних

## Установка
1. Скопируйте `ssbot.nro` в `sdmc:/switch/telegram-bot/`
2. Создайте `sdmc:/switch/telegram-bot/config.txt`:
   ```
   bot_token=1234567890:ABCdefGHIjklmNOPqrstUVwxyz
   chat_id=123456789
   ```
3. Запустите через hbmenu

## Сборка
Требуется: devkitPro + devkitA64 + libnx + portlibs.

```bash
git clone https://github.com/fungalspores/SSBot
cd SSBot
docker run --rm -v $PWD:/project devkitpro/devkita64 bash /project/build.sh
```

## Автор
- **Telegram:** @fspores
- Использует SDL2, libcurl, libturbojpeg
- На основе [switch-examples](https://github.com/switchbrew/switch-examples)

# SSBot — Nintendo Switch Screenshot Bot

![Screenshot](screenshot.jpg)

Send screenshots from your Nintendo Switch directly to Telegram — no PC needed.

## Features

- Browse all screenshots from `emuMMC/RAW1/Nintendo/Album/` with a dark SDL2 GUI
- **Filter by game** — L/R cycle through the games in your album, with real game names read from the console
- **Multi-select** — mark several screenshots and send them as one Telegram album (up to 10 per message)
- **Send as photo or as file** — photo shows inline, file keeps the original quality
- Send to **one or multiple Telegram chats** (supports ALL option)
- Optional caption via on-screen keyboard before sending
- Fullscreen preview
- Lazy thumbnail loading — only decodes visible images, cached as GPU textures
- Supports JPEG, PNG, BMP
- **Web Config** — configure everything from any browser on the same WiFi (port 7777), protected by a PIN
- Verified TLS to the Telegram API — the CA bundle ships inside the app, nothing to download
- Catppuccin Mocha color palette

## Controls

| Button | Action |
|--------|--------|
| A | Send the selection (or the screenshot under the cursor) |
| X | Select / deselect a screenshot |
| ZL | Clear the whole selection |
| L / R | Filter by game |
| ZR | Toggle send mode: photo / file |
| Y | Fullscreen preview |
| D-Pad | Navigate grid |
| B | Refresh screenshot list |
| − | About |
| + | Exit |

## Installation

1. Copy `ssbot.nro` to `sdmc:/switch/ssbot/`
2. Create `sdmc:/switch/ssbot/config.txt`:
   ```
   bot_token=1234567890:ABCdefGHIjklmNOPqrstUVwxyz
   chat_id=123456789
   ```
   Multiple chat IDs, plus the optional settings:
   ```
   bot_token=1234567890:ABCdefGHIjklmNOPqrstUVwxyz
   chat_id=111111111
   chat_id=222222222
   send_as=photo          # photo (default) or document
   insecure_tls=0         # 1 disables certificate checks — see below
   ```
3. Launch via hbmenu

Or skip the config file entirely and configure via browser (step below).

## Web Config

Once the app is running, open a browser on any device connected to the same WiFi and go to:

```
http://<Switch IP>:7777
```

The IP is shown in the top-right corner of the app, with a **6-digit PIN** right
above it. The browser will ask for a login: the username can be anything, the
password is that PIN. It is regenerated every time SSBot starts.

From there you can set the bot token, the chat IDs and the send mode. Hit Save —
the app reloads the config instantly. The saved token is never displayed back in
the page; leave the token field blank to keep the one already stored.

> The config page runs over plain HTTP on your local network. The PIN keeps
> other people on the same WiFi out, but anyone able to sniff that network can
> still read the traffic. Don't expose port 7777 to the internet.

## TLS

SSBot talks to `api.telegram.org` over HTTPS and verifies the server
certificate. **You don't have to do anything** — a Mozilla CA bundle
([`romfs/cacert.pem`](romfs/cacert.pem)) is built into the `.nro` and unpacked to
`sdmc:/switch/ssbot/cacert.pem` on first run.

To use a newer bundle, just replace that file — one on the SD card always wins
over the built-in copy. Fresh versions live at <https://curl.se/docs/caextract.html>.

If no bundle can be read at all, sending is blocked and the app says so. You can
override that with `insecure_tls=1` in the config, or the *Allow insecure TLS*
checkbox in the web config — but then your bot token travels over a connection
nobody has verified, and anyone in the middle can capture it.

> The bundled `cacert.pem` is Mozilla's root CA list as redistributed by the curl
> project, licensed under MPL 2.0. Its extraction date is in the file header.

## Game grouping

Screenshots are grouped by the game that produced them. Real game names come
from the console's own album database (`capsa`) plus the title metadata (`ns`).
If that lookup isn't available — for example when running on sysMMC while
reading an emuMMC album — groups fall back to the stable hash in each filename
and are labelled `Game a1b2c3d4`.

## Getting a Telegram Bot Token

1. Open Telegram, find [@BotFather](https://t.me/BotFather)
2. Send `/newbot`, follow the instructions
3. Copy the token into `config.txt` or the web config page

## Build

Requirements: Docker

```bash
git clone https://github.com/fungalspores/SSBot
cd SSBot
docker run --rm -v $PWD:/project devkitpro/devkita64 bash /project/build.sh
```

Output: `ssbot.nro`

## Developer

- **Telegram:** [t.me/fspores](https://t.me/fspores)
- Uses SDL2, SDL2_image, SDL2_gfx, libcurl, libturbojpeg, libpng, libnx

---

# SSBot — Бот для отправки скриншотов с Nintendo Switch в Telegram

![Скриншот](screenshot.jpg)

Отправляйте скриншоты прямо с Nintendo Switch в Telegram — без компьютера.

## Возможности

- Просмотр скриншотов из `emuMMC/RAW1/Nintendo/Album/` через тёмный SDL2 GUI
- **Фильтр по игре** — L/R листают игры из альбома, названия берутся с самой консоли
- **Мультивыбор** — отметьте несколько скриншотов и отправьте их одним альбомом (до 10 в сообщении)
- **Отправка фото или файлом** — фото показывается прямо в чате, файл сохраняет исходное качество
- Отправка в **один или несколько Telegram-чатов** (есть опция ALL — отправить во все)
- Подпись к скриншоту через экранную клавиатуру
- Полноэкранный предпросмотр
- Ленивая загрузка — декодирует только видимые изображения и кэширует их текстуры
- Поддержка JPEG, PNG, BMP
- **Web Config** — настройка через браузер по WiFi (порт 7777) под PIN-кодом
- Проверка TLS-сертификата Telegram — набор корневых сертификатов вшит в приложение, скачивать нечего
- Палитра Catppuccin Mocha

## Управление

| Кнопка | Действие |
|--------|---------|
| A | Отправить выбранное (или скриншот под курсором) |
| X | Отметить / снять отметку |
| ZL | Снять все отметки |
| L / R | Фильтр по игре |
| ZR | Переключить режим: фото / файл |
| Y | Предпросмотр на весь экран |
| D-Pad | Навигация по сетке |
| B | Обновить список |
| − | О приложении |
| + | Выход |

## Установка

1. Скопируйте `ssbot.nro` в `sdmc:/switch/ssbot/`
2. Создайте `sdmc:/switch/ssbot/config.txt`:
   ```
   bot_token=1234567890:ABCdefGHIjklmNOPqrstUVwxyz
   chat_id=123456789
   ```
   Несколько чатов и дополнительные настройки:
   ```
   bot_token=1234567890:ABCdefGHIjklmNOPqrstUVwxyz
   chat_id=111111111
   chat_id=222222222
   send_as=photo          # photo (по умолчанию) или document
   insecure_tls=0         # 1 отключает проверку сертификата — см. ниже
   ```
3. Запустите через hbmenu

Или настройте через браузер (см. ниже) без создания файла.

## Web Config

Когда приложение запущено, откройте браузер на любом устройстве в той же сети и перейдите по адресу:

```
http://<IP Switch>:7777
```

IP отображается в правом верхнем углу приложения, а прямо над ним —
**6-значный PIN**. Браузер спросит логин: имя пользователя любое, пароль — этот
PIN. Он генерируется заново при каждом запуске SSBot.

Там задаются токен, chat ID и режим отправки. Нажмите Save — конфиг применяется
мгновенно. Сохранённый токен обратно на страницу не выводится; оставьте поле
пустым, чтобы не менять его.

> Страница конфига работает по обычному HTTP в локальной сети. PIN не пускает
> посторонних из той же WiFi, но тот, кто может слушать трафик сети, всё равно
> его увидит. Не выставляйте порт 7777 в интернет.

## TLS

SSBot ходит на `api.telegram.org` по HTTPS и проверяет сертификат сервера.
**Делать ничего не нужно** — набор корневых сертификатов Mozilla
([`romfs/cacert.pem`](romfs/cacert.pem)) вшит в `.nro` и при первом запуске
разворачивается в `sdmc:/switch/ssbot/cacert.pem`.

Чтобы поставить более свежий набор, просто замените этот файл — версия на
SD-карте всегда важнее встроенной. Свежие сборки:
<https://curl.se/docs/caextract.html>.

Если прочитать не удалось ни один набор, отправка блокируется с явным
сообщением. Обойти это можно через `insecure_tls=1` в конфиге или галочку
*Allow insecure TLS* в веб-интерфейсе — но тогда токен бота уходит по
непроверенному соединению, и перехватить его может любой, кто окажется в
середине.

> Вшитый `cacert.pem` — это список корневых CA от Mozilla в редакции проекта
> curl, лицензия MPL 2.0. Дата выгрузки указана в шапке файла.

## Группировка по играм

Скриншоты группируются по игре. Настоящие названия берутся из альбомной базы
самой консоли (`capsa`) и метаданных тайтлов (`ns`). Если это недоступно —
например, запуск на sysMMC при чтении альбома emuMMC — группы опираются на
стабильный хэш в имени файла и подписываются как `Game a1b2c3d4`.

## Получение токена бота

1. Откройте Telegram, найдите [@BotFather](https://t.me/BotFather)
2. Отправьте `/newbot`, следуйте инструкциям
3. Скопируйте токен в `config.txt` или в веб-конфиг

## Сборка

Требования: Docker

```bash
git clone https://github.com/fungalspores/SSBot
cd SSBot
docker run --rm -v $PWD:/project devkitpro/devkita64 bash /project/build.sh
```

Результат: `ssbot.nro`

## Автор

- **Telegram:** [t.me/fspores](https://t.me/fspores)
- Использует SDL2, SDL2_image, SDL2_gfx, libcurl, libturbojpeg, libpng, libnx

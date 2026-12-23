# Внешний сервер PetBox

Один Linux-сервер с systemd обслуживает пару PetBox. Nginx принимает HTTPS на 443, Mosquitto принимает MQTTS на 8883, внутренние службы слушают только loopback. Для параллельной работы у каждой колонки свои голосовой шлюз и музыкальный портал. Служба сообщений общая, у каждого устройства свои учётные данные MQTT и HTTPS. Домашний компьютер после настройки не нужен.

Профиль с облачным распознаванием задаёт `stt_backend: "groq"` и `groq_stt: {"model": "whisper-large-v3-turbo", "key_env": "GROQ_API_KEY"}`. Ключ используется и для основного Qwen через Groq. GigaChat остаётся следующим поставщиком в очереди `llm` со своим ключом. Озвучку выполняет Piper на CPU. Пример голосового профиля приведён в [описании облачного стенда](cloud-experiment.md#голосовой-профиль).

Для местного резерва в профиле `groq` или `cloud` задайте `cloud_stt_fallback: "gigaam"` и каталог модели в `gigaam_model`. Для Vosk используйте `cloud_stt_fallback: "vosk"` и `vosk_model`. После 429 шлюз использует резерв на время `Retry-After`. При временной ошибке или тайм-ауте резерв обрабатывает текущую реплику. По истечении паузы шлюз снова обращается к основному поставщику. [Экспорт GigaAM v3 CTC](https://huggingface.co/istupakov/gigaam-v3-onnx/tree/322c3b29492673eb7d0b434bfa9dfb8653e34d02) · [Модели Vosk](https://alphacephei.com/vosk/models)

Параметр `cloud_stt_streaming: true` разрешает колонке отправлять PCM во время речи через профиль с местным резервом. Для потока на маршруте Nginx `/speech` действуют `proxy_http_version 1.1` и `proxy_request_buffering off`. Параметр `gigaam_threads` задаёт один или два потока CPU. Для резерва по умолчанию используется один поток, для профиля с основным GigaAM два.

Для стенда используется Linux x86-64 с Ubuntu 24.04 LTS. На стенде [D-187](agent/decisions.md#d-187--active--2026-12-04--сменяемые-облачные-модели-голосового-шлюза) стек с Vosk small и Piper занимал до 486 МиБ RSS при одном голосовом клиенте и имитаторе облака. Для двух профилей измерьте общую память и время ответа при одновременных диалогах на выбранном VPS. Ёмкость архива зависит от числа вложений. Минута PCM16 16 кГц занимает около 1,9 МБ.

Отдельный [экспериментальный профиль](cloud-experiment.md) использует Groq Whisper и Piper.

## Установка

В примерах замените `petbox.example.net` на DNS-имя сервера и значения в угловых скобках на отдельные секреты. Разрешите входящие TCP 80, 443 и 8883 и свой доступ SSH. Имя должно указывать на VPS, включая запись AAAA, если она задана. Команды установки выполняются в оболочке администратора. Закрепите доверенный коммит в `/srv/petbox/app`. На сервере системные службы читают этот каталог без права записи.

```sh
apt update
apt install ca-certificates certbot curl git libmosquitto1 mosquitto mosquitto-clients \
  nginx openssl python3-venv sqlite3 unzip
useradd --system --user-group --no-create-home --shell /usr/sbin/nologin petbox-voice
useradd --system --user-group --no-create-home --shell /usr/sbin/nologin petbox-messages
install -d -m 755 /srv/petbox /srv/petbox/models
install -d -m 755 /etc/petbox
install -d -m 750 -o root -g petbox-voice /etc/petbox/voice
install -d -m 750 -o root -g petbox-messages /etc/petbox/messages
install -d -m 750 -o root -g mosquitto /etc/mosquitto/petbox
git clone https://github.com/Coal56AB/PetBox.git /srv/petbox/app
git -C /srv/petbox/app checkout --detach <проверенный-коммит>
python3 -m venv /srv/petbox/venv
/srv/petbox/venv/bin/python -m pip install vosk==0.3.45 piper-tts==1.8.0
cd /srv/petbox/models
curl -fLO https://alphacephei.com/vosk/models/vosk-model-small-ru-0.22.zip
unzip vosk-model-small-ru-0.22.zip
voice_base=https://huggingface.co/rhasspy/piper-voices/resolve/cf910fb59f1d79ab3b625a63993a108751c6c25d/ru/ru_RU/denis/medium
curl -fLO "$voice_base/ru_RU-denis-medium.onnx"
curl -fLO "$voice_base/ru_RU-denis-medium.onnx.json"
```

После выбора коммита выполните `git -C /srv/petbox/app submodule update --init Server`. Общий запуск [Server/Main](../Server/README.md#общий-запуск) поднимает Яндекс Музыку, VKAPI, голосовой шлюз и, при наличии `messages.config`, сервер сообщений и подарков. Mosquitto настраивается отдельно. Разделы ниже описывают также запуск отдельных служб.

Для местных учётных данных создавайте отдельные значения командой `openssl rand -hex 32`. Закрытые JSON-файлы принадлежат root и группе соответствующей службы, режим `0640`. Файл переменных окружения голосового шлюза принадлежит root, режим `0600`. Рабочий checkout, конфигурации и данные расположены отдельно. [Vosk](https://alphacephei.com/vosk/models) · [Piper](https://github.com/OHF-Voice/piper1-gpl)

## Сертификаты

Сначала используйте стандартный HTTP-сайт Nginx с корнем `/var/www/html` для получения публичного сертификата, затем установите конфигурацию HTTPS из следующего раздела.

```sh
certbot certonly --webroot -w /var/www/html --cert-name petbox.example.net -d petbox.example.net
```

У локальных HTTPS-сервисов отдельные сертификаты. Nginx проверяет их по отдельности. Публичный сертификат при этом остаётся единственным сертификатом, который видят устройства.

```sh
for part in voice messages; do
  dir="/etc/petbox/$part"
  umask 077
  openssl req -x509 -newkey rsa:2048 -nodes -days 825 -sha256 \
    -subj "/CN=petbox-$part.internal" \
    -addext "subjectAltName=DNS:petbox-$part.internal" \
    -keyout "$dir/key.pem" -out "$dir/cert.pem"
  chown "root:petbox-$part" "$dir/key.pem"
  chmod 0640 "$dir/key.pem"
  install -m 0644 "$dir/cert.pem" "/etc/petbox/$part-ca.pem"
done
```

Перед сроком окончания локального сертификата остановите соответствующую службу, повторите генерацию для её каталога, обновите публичную копию сертификата, запустите службу и перезагрузите конфигурацию Nginx. Возобновление публичного сертификата выполняет Certbot. Чтобы передать обновлённый ключ только брокеру, установите исполняемый hook `/etc/letsencrypt/renewal-hooks/deploy/petbox-tls` с режимом `0755` и владельцем root.

```sh
#!/bin/sh
set -eu
cert=/etc/letsencrypt/live/petbox.example.net
[ "${RENEWED_LINEAGE:-$cert}" = "$cert" ] || exit 0
dir=/etc/mosquitto/petbox
install -o root -g mosquitto -m 0640 "$cert/fullchain.pem" "$dir/server-chain.pem"
install -o root -g mosquitto -m 0640 "$cert/privkey.pem" "$dir/server-key.pem"
systemctl reload nginx
systemctl kill -s HUP --kill-who=main mosquitto
```

Для первой установки выполните только две команды `install` из hook до запуска брокера. После запуска проверьте `certbot renew --dry-run` и пробный запуск hook с текущим сертификатом. [Certbot](https://eff-certbot.readthedocs.io/en/stable/using.html#renewing-certificates) · [Mosquitto](https://mosquitto.org/man/mosquitto-conf-5.html)

## Конфигурация сервисов

`/etc/petbox/voice/config.json`

```json
{
  "listen": {"host": "127.0.0.1", "port": 8443, "cert": "cert.pem", "key": "key.pem"},
  "device_key_env": "PETBOX_VOICE_KEY",
  "history_file": "/var/lib/petbox-voice/history.sqlite3",
  "monitor_port": 8765,
  "monitor_audio": false,
  "stt_backend": "vosk",
  "vosk_model": "/srv/petbox/models/vosk-model-small-ru-0.22",
  "tts_backend": "command",
  "tts_command": ["/srv/petbox/venv/bin/python", "/srv/petbox/app/Server/VoiceGateway/voice_piper.py", "/srv/petbox/models/ru_RU-denis-medium.onnx"],
  "allow_paid_llm": false,
  "llm_timeout": 5,
  "llm": [
    {"provider": "groq", "url": "https://api.groq.com/openai/v1/chat/completions", "model": "qwen/qwen3.8-27b", "key_env": "GROQ_API_KEY", "free": true, "timeout": 1.8, "reasoning_effort": "none"},
    {"provider": "gemini", "url": "https://generativelanguage.googleapis.com/v1beta/openai/chat/completions", "model": "gemini-4-hydrogen", "key_env": "GEMINI_API_KEY", "free": true, "timeout": 1.6},
    {"provider": "openrouter", "url": "https://openrouter.ai/api/v1/chat/completions", "model": "google/gemma-4-26b-a4b-it:free", "key_env": "OPENROUTER_API_KEY", "free": true, "timeout": 1.5}
  ]
}
```

`/etc/petbox/voice/keys.env`

```ini
PETBOX_VOICE_KEY=<общий-ключ-голоса-для-доверенной-пары>
GROQ_API_KEY=<ключ-Groq>
GEMINI_API_KEY=<ключ-Gemini>
OPENROUTER_API_KEY=<ключ-OpenRouter>
```

Пулы могут работать с одним настроенным поставщиком. Строки ненастроенных ключей удалите. Используйте аккаунты или проекты Free без привязанного платного плана. Шлюз исключает записи `free: false`, но не может прочитать состояние биллинга Groq или Gemini. У OpenRouter используйте модель с суффиксом `:free`. Проверяйте доступность модели и квоты в личном кабинете каждого поставщика. Бесплатная квота распределяется между двумя колонками при общем ключе. Поиск по умолчанию использует Википедию, поэтому отдельный ключ поиска для первого запуска не нужен. [Groq](https://console.groq.com/docs/rate-limits) · [Gemini API](https://aistudio.google.com/docs/pricing#gemini-4-hydrogen) · [OpenRouter](https://openrouter.ai/docs/api_reference/limits)

`/etc/petbox/messages/config.json`

```json
{
  "data_dir": "/var/lib/petbox-messages",
  "listen": {"host": "127.0.0.1", "port": 9443, "cert": "cert.pem", "key": "key.pem"},
  "mqtt": {
    "host": "petbox.example.net",
    "port": 8883,
    "ca": "/etc/ssl/certs/ca-certificates.crt",
    "username": "delivery",
    "password": "<пароль-delivery>"
  },
  "devices": {
    "first": {"token": "<токен-first>", "peer": "second", "inbox": "petbox/first/inbox"},
    "second": {"token": "<токен-second>", "peer": "first", "inbox": "petbox/second/inbox"}
  }
}
```

Если адрес VPS за NAT недоступен с него самого, добавьте его имя в локальный `/etc/hosts` со значением `127.0.0.1`, сохранив имя в конфигурации MQTT. Тогда брокер доступен по loopback и проверка имени в сертификате продолжает работать.

`/etc/mosquitto/conf.d/petbox.conf`

```text
listener 8883
certfile /etc/mosquitto/petbox/server-chain.pem
keyfile /etc/mosquitto/petbox/server-key.pem
allow_anonymous false
password_file /etc/mosquitto/petbox/passwords
acl_file /etc/mosquitto/petbox/acl
```

Сохраните пакетные параметры `persistence true` и `persistence_location /var/lib/mosquitto/` в основном конфиге Mosquitto. У этого брокера должен быть только указанный слушатель. Создайте пароли интерактивно.

```sh
mosquitto_passwd -c /etc/mosquitto/petbox/passwords first
mosquitto_passwd /etc/mosquitto/petbox/passwords second
mosquitto_passwd /etc/mosquitto/petbox/passwords delivery
chown root:mosquitto /etc/mosquitto/petbox/passwords /etc/mosquitto/petbox/acl
chmod 0640 /etc/mosquitto/petbox/passwords /etc/mosquitto/petbox/acl
```

Содержимое `/etc/mosquitto/petbox/acl`, которое нужно сохранить перед командами `chown` и `chmod` выше.

```text
user first
topic read petbox/first/inbox

user second
topic read petbox/second/inbox

user delivery
topic write petbox/first/inbox
topic write petbox/second/inbox
```

`/etc/nginx/sites-available/petbox`. Публичный обработчик отдаёт только маршруты, которыми пользуется прошивка. Директивы буферизации и HTTP/1.1 сохраняют поток речи в обе стороны. [Nginx](https://nginx.org/en/docs/http/ngx_http_proxy_module.html)

```nginx
server {
    listen 80;
    server_name petbox.example.net;
    location ^~ /.well-known/acme-challenge/ { root /var/www/html; }
    location / { return 301 https://$host$request_uri; }
}

server {
    listen 443 ssl;
    server_name petbox.example.net;
    ssl_certificate /etc/letsencrypt/live/petbox.example.net/fullchain.pem;
    ssl_certificate_key /etc/letsencrypt/live/petbox.example.net/privkey.pem;
    ssl_session_timeout 30m;

    client_max_body_size 6m;
    proxy_http_version 1.1;
    proxy_set_header Authorization $http_authorization;
    proxy_ssl_verify on;
    proxy_ssl_server_name on;

    location = /speech {
        proxy_hide_header X-PetBox-Voice-TLS-Renew;
        add_header X-PetBox-Voice-TLS-Renew 1440 always;
        proxy_pass https://127.0.0.1:8443;
        proxy_ssl_name petbox-voice.internal;
        proxy_ssl_trusted_certificate /etc/petbox/voice-ca.pem;
        proxy_request_buffering off;
        proxy_buffering off;
        proxy_read_timeout 200s;
        proxy_send_timeout 200s;
    }

    location ~ ^/(pair$|diagnostics$|messages(?:/|$)) {
        proxy_pass https://127.0.0.1:9443;
        proxy_ssl_name petbox-messages.internal;
        proxy_ssl_trusted_certificate /etc/petbox/messages-ca.pem;
    }

    location / { return 404; }
}
```

Срок билета TLS составляет 30 минут. Голосовой маршрут сообщает срок фонового обновления 24 минуты от полного обмена. При отсутствии заголовка прошивка обновляет билет через 240 секунд. Для каждого дополнительного голосового профиля за Nginx задаются такие же параметры.

Если опубликована AAAA, добавьте к серверам соответственно `listen [::]:80;` и `listen [::]:443 ssl;`. Активируйте файл ссылкой в `/etc/nginx/sites-enabled/` и проверьте `nginx -t`.

### Удалённые настройки за Nginx

`remote_settings.py` принимает запросы по HTTPS. Nginx подключается к нему по loopback с проверкой сертификата. Служба работает от пользователя `petbox-settings` и хранит SQLite в постоянном каталоге.

```sh
useradd --system --user-group --no-create-home --shell /usr/sbin/nologin petbox-settings
install -d -o root -g petbox-settings -m 0750 /etc/petbox/settings
install -d -o petbox-settings -g petbox-settings -m 0700 /var/lib/petbox-settings
install -o root -g petbox-settings -m 0640 /etc/letsencrypt/live/petbox.example.net/fullchain.pem /etc/petbox/settings/cert.pem
install -o root -g petbox-settings -m 0640 /etc/letsencrypt/live/petbox.example.net/privkey.pem /etc/petbox/settings/key.pem
```

`/etc/petbox/settings/config.json` задаёт HTTPS origin страницы, адрес службы и постоянный каталог SQLite:

```json
{
  "listen": {"host": "127.0.0.1", "port": 9461, "cert": "/etc/petbox/settings/cert.pem", "key": "/etc/petbox/settings/key.pem"},
  "origin": "https://petbox.example.net",
  "data_dir": "/var/lib/petbox-settings",
  "devices": {}
}
```

В `devices` добавьте отдельный токен для каждого устройства и ограничьте чтение файла.

```sh
chown root:petbox-settings /etc/petbox/settings/config.json
chmod 0640 /etc/petbox/settings/config.json
```

`/etc/systemd/system/petbox-settings.service`:

```ini
[Unit]
After=network-online.target
Wants=network-online.target

[Service]
User=petbox-settings
Group=petbox-settings
ExecStart=/srv/petbox/venv/bin/python -u /srv/petbox/app/ESP32/tools/remote_settings.py /etc/petbox/settings/config.json
Restart=on-failure
RestartSec=3
NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=yes
PrivateTmp=yes
ReadWritePaths=/var/lib/petbox-settings
UMask=0077

[Install]
WantedBy=multi-user.target
```

В существующем HTTPS `server` Nginx добавьте маршрут перед обработчиком `location /`. Upstream тоже HTTPS, сертификат проверяется по системному хранилищу доверия:

```nginx
location ~ ^/(?:api/device/settings|api/device/pair|api/device/emoji|api/device/emoji-v2)$ {
    proxy_pass https://127.0.0.1:9461;
    proxy_ssl_name petbox.example.net;
    proxy_ssl_server_name on;
    proxy_ssl_verify on;
    proxy_ssl_trusted_certificate /etc/ssl/certs/ca-certificates.crt;
    proxy_ssl_verify_depth 4;
}
```

После настройки выполните `systemctl daemon-reload`, `systemctl enable --now petbox-settings`, проверьте `nginx -t` и перезагрузите Nginx. При продлении сертификата повторите две команды `install` для PEM-файлов и перезапустите службу.

### Единый веб-интерфейс

[Server/Web](../Server/Web/README.md) использует ту же SQLite удалённых настроек. Устройство посещает штатные маршруты `/api/device/settings` и `/api/device/pair`. Браузер открывает `/` или `/settings`. Владелец регистрирует учётную запись и сканирует QR с экрана «Удалённый доступ», а администратор видит зарегистрированные устройства и их службы.

Подготовьте `/etc/petbox/web.json`, `/etc/petbox/web.env`, `/etc/petbox/web-voice-profiles.json` и каталог `/var/lib/petbox-web` по инструкции веб-портала. Действующий адрес владельца — [mypetbox.ru](https://mypetbox.ru/).

```sh
install -m 0644 /srv/petbox/app/Server/Web/petbox-web.service /etc/systemd/system/
install -m 0644 /srv/petbox/app/Server/Web/petbox-web-voice.service /etc/systemd/system/
install -m 0644 /srv/petbox/app/Server/Web/petbox-web-voice.timer /etc/systemd/system/
install -m 0644 /srv/petbox/app/Server/Web/petbox-web-voice.path /etc/systemd/system/
runuser -u petbox-settings -- /srv/petbox/venv/bin/python \
  /srv/petbox/app/Server/Web/main.py /etc/petbox/web.json --create-admin admin
systemctl daemon-reload
systemctl enable --now petbox-web.service petbox-web-voice.timer petbox-web-voice.path
```

В основном HTTPS `server` Nginx направьте следующие маршруты веб-приложению. Исключите `/` из прежнего музыкального маршрута и удалите прежние браузерные маршруты настройки `/api/settings` и `/api/pair`. Маршруты музыкальных устройств и голосовых шлюзов сохраните.

```nginx
location = / { proxy_pass http://127.0.0.1:9462; proxy_set_header Host $host; }
location = /settings { proxy_pass http://127.0.0.1:9462; proxy_set_header Host $host; }
location ^~ /web/ {
    client_max_body_size 8m;
    proxy_pass http://127.0.0.1:9462;
    proxy_set_header Host $host;
    proxy_set_header X-Real-IP $remote_addr;
    proxy_set_header X-Forwarded-Proto https;
    proxy_set_header Origin $http_origin;
}
location = /api/pair { return 404; }
location = /api/settings { return 404; }
```

Для удалённого обновления расширьте действующий блок HTTPS-прокси службы настроек маршрутом `/api/device/firmware` на тот же `127.0.0.1:9461`. Путь `/api/device/firmware/image/` направьте туда же отдельным блоком с `proxy_buffering on` и `access_log off`. Вкладка «Прошивка» принимает подписанный `.bin` текущего варианта устройства и передаёт задание колонке. Первая установка приложения с поддержкой удалённого обновления выполняется через USB, последующие выпуски загружаются через веб-портал.

На действующем VPS `mypetbox.ru` и `www.mypetbox.ru` направлены на `194.87.1.82`. Сертификат Let's Encrypt для обоих имен выпускается через `certbot certonly --webroot -w /var/www/html --cert-name mypetbox.ru -d mypetbox.ru -d www.mypetbox.ru`. Hook `petbox-domain-tls` перезагружает Nginx при продлении этого сертификата. HTTP и HTTPS для `www` перенаправляются на `https://mypetbox.ru`.

Основной HTTPS-хост и прежний `194-87-1-82.sslip.io` используют общие маршруты из `/etc/nginx/snippets/petbox-routes.conf`. В конфигурациях `/etc/petbox/settings/config.json` и `/etc/petbox/web.json` задан `origin` `https://mypetbox.ru`. Регистрация кода возвращает этот публичный адрес, из которого колонка формирует QR. Запросы к страницам `/` и `/settings` на прежнем домене перенаправляются на `https://mypetbox.ru` с сохранением пути. В браузерном маршруте `/web/` заголовок `Origin` передается как `$petbox_web_origin`. В `/etc/nginx/conf.d/petbox-web-origin.conf` проверяется соответствие имени хоста и источника запроса и передается действующий origin приложения:

```nginx
map_hash_bucket_size 128;
map "$host:$http_origin" $petbox_web_origin {
    default "";
    "194-87-1-82.sslip.io:https://194-87-1-82.sslip.io" https://mypetbox.ru;
    "mypetbox.ru:https://mypetbox.ru" https://mypetbox.ru;
}
```

Существующие адреса API колонок и сертификаты их служб сохраняются. Учетные записи и устройства используют единый публичный портал.

### Два голоса Piper

Установите `piper-tts==1.9.0` в среду Python, в которой запускается голосовой шлюз. Скачайте модели `ru_RU-irina-medium` и `ru_RU-denis-medium`. Рядом с каждым файлом `.onnx` положите соответствующий `.onnx.json`. [Piper](https://github.com/OHF-Voice/piper1-gpl) · [Модели голосов](https://huggingface.co/rhasspy/piper-voices/tree/main/ru/ru_RU)

Для более высокого и выразительного женского голоса укажите в `piper.female` путь к `ru_RU-sova200-medium.onnx`. Этот вариант используется на стенде владельца. [Модель Sova200](https://huggingface.co/rraaww/ru_piper)

Для мужского голоса Евгений из Silero установите CPU-версию PyTorch и модель русского языка в окружение действующего голосового шлюза. [Silero](https://github.com/snakers4/silero-models)

```bash
/srv/petbox/venv/bin/python -m pip install torch==2.8.0 --index-url https://download.pytorch.org/whl/cpu
/srv/petbox/venv/bin/python -m pip install num2words==0.5.14
curl -fL -o /srv/petbox/models/v5_6_ru.pt https://models.silero.ai/models/tts/ru/v5_6_ru.pt
```

Добавьте в конфигурацию `"silero": {"male": "/srv/petbox/models/v5_6_ru.pt", "threads": 1, "rate": 0.85}`. При наличии этого объекта мужские ответы озвучивает Silero, женские — Piper. `silero.rate` задаёт темп мужского голоса относительно исходного (1.0 по умолчанию), `piper.rate` относится к Piper. Без объекта `silero` оба голоса выбираются по путям `piper.female` и `piper.male`.

Экспериментальная интонация Евгения включается в настройках выбранного профиля полем `silero.expressive_temperament: true`. Шлюз использует действующую настройку характера (сухой, обычный, живой) в запросах колонки и веб-диалога. Темп модели сохраняется; сухой характер получает более низкую высоту и сдержанные восклицания, живой — повышенную высоту и мягкий логический акцент одного слова во фразе. Обычный сохраняет исходный синтез. Значение `false` или отсутствие поля возвращает прежнюю озвучку после перезапуска службы профиля. При ошибке экспериментальной разметки Silero повторяет синтез с обычной интонацией.

Задайте поля ниже в конфигурации голосового шлюза. Относительные пути отсчитываются от её каталога. `rate` задаёт темп относительно голоса модели, по умолчанию 1.0. `threads` задаёт один или два потока CPU, по умолчанию один. После запуска модели остаются в памяти.

```json
{
  "tts_backend": "piper",
  "piper": {
    "female": "/srv/petbox/models/ru_RU-irina-medium.onnx",
    "male": "/srv/petbox/models/ru_RU-denis-medium.onnx",
    "rate": 1.14,
    "threads": 2
  }
}
```

## Автозапуск и диагностика

Файл `petbox-voice.service` ниже предназначен для одного голосового профиля. Для пары с независимыми диалогами используйте [шаблон профиля](#подключение-двух-petbox). Служба сообщений запускается одинаково в обоих вариантах.

`/etc/systemd/system/petbox-voice.service`

```ini
[Unit]
Description=PetBox voice gateway
After=network-online.target
Wants=network-online.target

[Service]
User=petbox-voice
Group=petbox-voice
StateDirectory=petbox-voice
StateDirectoryMode=0700
EnvironmentFile=/etc/petbox/voice/keys.env
Environment=PYTHONDONTWRITEBYTECODE=1
ExecStart=/srv/petbox/venv/bin/python -u /srv/petbox/app/Server/VoiceGateway/voice_gateway.py /etc/petbox/voice/config.json
Restart=on-failure
RestartSec=3
NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=yes
PrivateTmp=yes
UMask=0077

[Install]
WantedBy=multi-user.target
```

`/etc/systemd/system/petbox-messages.service`

```ini
[Unit]
Description=PetBox message archive
After=network-online.target mosquitto.service
Wants=network-online.target mosquitto.service

[Service]
User=petbox-messages
Group=petbox-messages
Environment=PYTHONDONTWRITEBYTECODE=1
ExecStart=/srv/petbox/venv/bin/python -u /srv/petbox/app/Server/Messages/message_server.py /etc/petbox/messages/config.json
Restart=on-failure
RestartSec=3
StateDirectory=petbox-messages
StateDirectoryMode=0700
NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=yes
PrivateTmp=yes
UMask=0077

[Install]
WantedBy=multi-user.target
```

```sh
systemd-analyze verify /etc/systemd/system/petbox-voice.service /etc/systemd/system/petbox-messages.service
systemctl daemon-reload
systemctl enable mosquitto petbox-messages petbox-voice nginx
systemctl restart mosquitto
systemctl start petbox-messages petbox-voice nginx
systemctl reload nginx
systemctl is-active mosquitto petbox-messages petbox-voice nginx
journalctl -u petbox-voice -u petbox-messages -u mosquitto -b --no-pager -n 50
```

Из внешней сети запросы `POST /speech` и `GET /pair` без паролей должны вернуть 401, а путь `/monitor` — 404. Страницу журнала откройте через `ssh -L 8765:127.0.0.1:8765 user@petbox.example.net` и локальный адрес `http://127.0.0.1:8765/`. Проверяйте время распознавания, переход на резервную модель и доступность озвучки по журналу. После перезагрузки VPS ещё раз проверьте состояния служб и короткую реплику. [systemd](https://www.freedesktop.org/software/systemd/man/latest/systemd.exec.html)

Авторизованный `POST /diagnostics` принимает технические журналы устройств. В каталоге `/var/lib/petbox-messages/diagnostics/<device>/` файлы `*.log` с порядковыми номерами содержат последние 1 ГиБ журнала и индекса. Чтение выполняется администратором непосредственно с VPS. Для гостевой проверки маршрут должен возвращать 401. Журнал голосовых запросов доступен через `journalctl -u petbox-voice -u petbox-profile@musya --grep=voice_trace`, при этом долговременное сохранение выполняет обычный постоянный архив journald.

## Архив и восстановление

Снимайте резервную копию архива сообщений в период без передачи. Метаданные SQLite и вложения копируются вместе. Для короткой остановки и гарантированного повторного запуска службы выполните от root.

```sh
(
  set -eu
  umask 077
  install -d -m 0700 /var/backups/petbox
  trap 'systemctl start petbox-messages' EXIT
  systemctl stop petbox-messages
  test "$(sqlite3 /var/lib/petbox-messages/history.sqlite3 'PRAGMA integrity_check;')" = ok
  tar -C / -czf "/var/backups/petbox/messages-$(date -u +%F-%H%M%S).tar.gz" var/lib/petbox-messages
)
```

Храните закрытую копию архива, `/etc/petbox`, конфигов и паролей Mosquitto, файлов systemd и конфигурации Nginx на отдельном носителе. Для восстановления остановите сервер сообщений, сохраните текущий каталог отдельно, разверните архив с правами `petbox-messages`, проверьте SQLite и запустите службу. Устройства повторно сверяют архив по HTTPS после переподключения MQTT. Резервное сохранение базы постоянных сессий брокера выполняйте после штатной остановки Mosquitto, если нужно сохранить необработанные сигналы.

## Подключение двух PetBox

Для параллельной работы используйте два экземпляра [Server/Main](../Server/README.md#две-колонки-на-одном-сервере) с секцией `voice_gateway` в каждом. Храните `server.json`, `voice.json` и `keys.env` отдельно в каталогах `/etc/petbox/profiles/one` и `/etc/petbox/profiles/two`. Ключи музыки и `PETBOX_VOICE_KEY` различаются для каждого профиля. Оба шлюза могут обращаться к одним облачным API. Выбранные лимиты API действуют на их суммарную нагрузку.

| Параметр | Первая колонка | Вторая колонка |
|---|---|---|
| Голосовой шлюз на loopback | 8443 | 8453 |
| Локальный монитор, если включён | 8765 | 8766 |
| Каталог состояния | `/var/lib/petbox-profile-one` | `/var/lib/petbox-profile-two` |
| Публичный путь голоса | `/speech/one` | `/speech/two` |

Укажите в каждом конфиге голосового шлюза `history_file` в его каталоге состояния. Для музыки используйте тот же каталог для файлов сессий Яндекс Музыки и VK. Секции `messages` в обоих профилях опустите, если общая служба `petbox-messages.service` уже настроена. Для VKAPI укажите готовый бинарник в `vkapi.executable`.

Для QR Яндекс Музыки через Music Assistant укажите в `music_portal` поля `yandex_assistant_url` и `yandex_assistant_settings`. Первое поле содержит адрес API на loopback, второе указывает на `settings.json` отдельного экземпляра Music Assistant. Служба профиля должна иметь право чтения этого файла. Bearer этого экземпляра хранится как `PETBOX_YANDEX_ASSISTANT_BEARER` в закрытом `keys.env` профиля. Установите Pillow, zxing-cpp и cryptography в среду портала. [Установка Music Assistant](https://www.music-assistant.io/installation/)

На действующем VPS порталу Муси соответствует контейнер `petbox-ma-musya` на `127.0.0.1:8095`, порталу Луны — `petbox-ma-luna` на `127.0.0.1:8096`. Для основного `petbox-music.service` аргументы `--yandex-assistant-url` и `--yandex-assistant-settings` заданы через `/etc/systemd/system/petbox-music.service.d/yandex-assistant.conf`, ключ хранится в `/etc/petbox/music/keys.env`. Каталог настроек Луны — `/var/lib/petbox-ma-luna`. Проверку QR выполняют через `/device/login` своего HTTPS-профиля, незавершённый вход отменяют через `/device/logincancel`.

В Nginx на общем HTTPS-имени создайте два точных маршрута. Для `location = /speech/one` укажите `proxy_pass https://127.0.0.1:8443/speech;`, а для `location = /speech/two` укажите `proxy_pass https://127.0.0.1:8453/speech;`. При отдельных HTTPS-именах музыкальных порталов можно добавить `location = /speech` к каждому из них и направить его на голосовой шлюз того же профиля. Сохраните параметры потоковой передачи, заголовок `Authorization` и проверку сертификатов из исходного блока `/speech`. Если локальные сертификаты различаются, укажите для каждого маршрута свой доверенный PEM и имя сертификата. Общие маршруты сообщений используйте для обеих колонок.

```sh
install -m 0644 /srv/petbox/app/Server/Main/petbox-profile@.service /etc/systemd/system/
systemctl daemon-reload
# При переходе с одиночного шлюза отключите его unit перед запуском профилей.
# systemctl disable --now petbox-voice.service
systemctl enable --now petbox-profile@one petbox-profile@two
systemctl is-active petbox-profile@one petbox-profile@two
```

Для каждой колонки запишите полный HTTPS-адрес её маршрута в `VOICE.URL` и соответствующий голосовой ключ в `VOICE.KEY` либо сохраните их в веб-профиле голосового сервиса. При смене имени питомца адреса и ключи остаются прежними. Параметры `PETBOX/MESSAGES/PAIR.JSON` берутся из [примера регистрации](architecture.md#пример-регистрации-пары). Укажите `https_base` без порта, `mqtt_uri` с портом 8883 и учётные данные каждого устройства. Если публичная цепочка проверяется встроенными корнями, файлы `VOICE.CRT` и `PAIR.CRT` не нужны. При отсутствии нужного корня используйте соответствующий CA в PEM.

Для приёмки одновременно задайте разные вопросы обеим колонкам, затем задайте по уточнению. Проверьте ответы, собственные музыкальные очереди и доставку сообщения в обе стороны. Перезапустите один профиль, пока вторая колонка отвечает или играет музыку.

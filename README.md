# Umedia+

Медиаплеер для Android TV и приставок абонентов Unet. Телевизор получает каталог, обложки и видео непосредственно из Umedia. Для первого просмотра нужны подключение Unet с доступом к Umedia и Android 9 или новее.

**[Универсальный APK](https://github.com/beanbo/UmediaPlus/releases/latest/download/UmediaPlus-TV.apk)** · **[Компактный APK для 32-битных ARM-телевизоров](https://github.com/beanbo/UmediaPlus/releases/latest/download/UmediaPlus-TV-armv7.apk)** · [Первый запуск с флешки](docs/install-tv.md)

**[Скачать шлюз для Windows](https://github.com/beanbo/UmediaPlus/releases/latest/download/UmediaPlus-Gateway-Windows-x64.zip)** · [Установка и обновление шлюза](docs/gateway.md)

Для Android 6 есть [отдельный предварительный APK](https://github.com/beanbo/UmediaPlus/releases/tag/android6-v1.45.3).

Начиная с 1.45.3 Umedia+ сам показывает новые версии с GitHub на главном экране. Проверить вручную можно в **Настройки → Проверить обновление**.

| Что хочется сделать | Что понадобится |
|---|---|
| Открыть фильм, выбрать серию, найти название, продолжить просмотр | Только APK |
| Смотреть YouTube внутри Umedia+ и читать синхронизированные тексты песен (LRCLIB) | [Домашний шлюз на Windows](docs/gateway.md) и [компоненты YouTube](docs/youtube.md) |
| Спросить Троя голосом или текстом | Шлюз и [свой ключ OpenAI, Anthropic, Gemini или другого совместимого сервиса](docs/troy.md) |
| Получать из TMDB описания серий, кадры, [коллекции фильмов](docs/movie-collections.md) и улучшенные рекомендации | Шлюз и [личный ключ TMDB](docs/tmdb.md) |
| Хранить следующие серии на диске ПК и распознавать треки в фильмах (Shazam) | Шлюз и [настройка подготовки серий](docs/episodes.md) |

Поддерживаются пульт и экранная клавиатура. Для голосового ввода нужен системный распознаватель речи. Адрес шлюза и код подключения показывает программа на вашем ПК.

[Все файлы релиза и контрольные суммы](https://github.com/beanbo/UmediaPlus/releases/latest) · [Сборка из исходников](docs/build.md) · [Лицензии](docs/licenses.md)

Umedia+ — независимый клиент. Доступность каталога и видео определяется услугой Umedia в сети абонента.

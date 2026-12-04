# Сборка

Публичная сборка не требует файла `.env`. Идентификатор приложения Android — `org.umediaplus.tv`. Каталог, распознавание форматов и отрисовка обложек входят в исходники.

## Android TV

На Windows установите Qt 6.11.0 с комплектами MinGW x64, Android armv7, arm64-v8a и x86_64, а также CMake, Ninja, JDK 17, Android SDK Platform 36, Build Tools и NDK 26.3.11579264. Для загрузки зависимостей требуется Python 3.11 или новее. Используйте короткий путь к клону без пробелов.

В PowerShell из корня клона выполните следующую команду. Замените пути на свои.

```powershell
.\tools\build-android.ps1 -Qt 'C:\Qt\6.11.0' -Sdk "$env:LOCALAPPDATA\Android\Sdk" -Jdk 'C:\Tools\jdk-17'
```

Скрипт загрузит указанные версии libVLC и OpenSSL, проверит SHA‑256 и соберёт один универсальный release APK. Gradle загрузит Media3 и NextLib из репозиториев Android и Maven Central. Сборка каждой версии получает свою папку. После упаковки скрипт проверяет разрешения в итоговом манифесте APK, включая добавленные зависимостями. Для установки собственной сборки выровняйте её утилитой `zipalign` и подпишите своим ключом через `apksigner`. Для последующих обновлений этой установки используйте тот же ключ. [Подпись APK](https://developer.android.com/tools/apksigner)

## Шлюз и окно Windows

Установите инструменты Qt MinGW 13.1, Ninja, CMake и .NET Framework 4.8. В PowerShell из корня клона запустите `.\windows\build.ps1`. В папке `dist` появится архив для Windows x64. В нём уже есть библиотеки времени выполнения.

Для проверки протоколов Троя включите тесты параметром CMake `-DUMP_BUILD_TESTS=ON` при `-DUMP_BUILD_CLIENT=OFF`, соберите цель `public_services_test` и запустите `ctest --test-dir build-gateway --output-on-failure`. Тест передаёт два последовательных сообщения каждому адаптеру и проверяет ответы на отказ провайдера.

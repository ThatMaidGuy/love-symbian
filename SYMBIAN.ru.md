# LÖVE 11.4 для Symbian^3

Нативный порт [LÖVE 11.4](https://love2d.org) («Mysterious Mysteries») для
Symbian^3 / Belle, ориентированный на Nokia C6-01 и похожие телефоны с ARMv5
и VideoCore III (OpenGL ES 2.0).  Ветка основана на апстрим-теге `11.4`;
вся Symbian-специфичная часть лежит в `platform/symbian/` и в небольшом числе
`#ifdef LOVE_SYMBIAN`-правок ядра LÖVE.

> English version: [SYMBIAN.md](SYMBIAN.md).

## Состояние

Проверено на **Nokia C6-01** (Symbian^3, ARM11, 640×360, Broadcom VideoCore III,
OpenGL ES 2.0): демо и Lua-самотест проходят с зелёными проверками графики,
шрифтов, изображений, видео, физики, потоков, system, воспроизведения звука и
аудио-эффектов.

| Область | Состояние |
| --- | --- |
| `love.audio` / `love.sound` | WAV (Wuff), OGG Vorbis, FLAC (dr_flac), MP3 (dr_mp3 через mpg123-совместимый слой), трекерная музыка через libmodplug (MOD/S3M/XM/IT и ещё ~25 форматов). Static/stream/queueable источники; громкость, pitch, циклы, seek/tell, базовая 3D-аттенюация. |
| Аудио-эффекты (EFX) | `love.audio.setEffect/getEffect`, `Source:setEffect`, `Source:setFilter`: reverb, chorus, distortion, echo, flanger, ring modulator, compressor, equalizer и фильтры lowpass/highpass/bandpass, реализованные в программном микшере. |
| Захват микрофона | Реализован поверх `CMdaAudioInputStream` (`getRecordingDevices`, `RecordingDevice:start/stop/getData`). Добавлен в самотест демо; проверка на устройстве ещё не проводилась (разработка остановлена раньше). |
| `love.physics` | Полноценный Box2D. |
| `love.thread` | Настоящие pthread, мьютексы, condition variables, каналы и Lua-потоки. |
| `love.graphics` | GLES2-рендерер, canvas/FBO, шейдеры (проверяются драйвером вместо glslang), шрифты FreeType, скриншоты. |
| `love.image` | PNG, JPEG, BMP, TGA, HDR, EXR, DDS, PVR, KTX, PKM, ASTC. |
| `love.video` | Theora через libtheora с YUV-шейдером (только видео, как и в апстриме). |
| `love.system` | `getOS()` → `"Symbian"`; буфер обмена (в памяти процесса), `vibrate()` через `CHWRMVibra`, `getProcessorCount()` = 1. `openURL()` возвращает `false`, `getPowerInfo()` — `unknown`. |
| `love.joystick` | Модуль есть, устройств 0 (бэкенда джойстиков нет). |
| `love.window`, `love.event`, `love.keyboard`, `love.mouse`, `love.touch` | Реализованы SDL2-шимом; одно касание приходит и как mouse-, и как touch-событие. |

### Известные ограничения

- **Canvas в формате RGBA4.** VideoCore III не заявляет `GL_OES_rgb8_rgba8`
  и `GL_ARM_rgba8`, поэтому LÖVE использует 16-битный фолбэк `RGBA4444`.
  `Canvas:newImageData()` корректно читает такие canvas'ы (пиксели читаются как
  RGBA8 и упаковываются обратно). Обычные текстуры — RGBA8.
- **EFX-эффекты — приближённые** (не побитовая точность OpenAL Soft). EAX
  reverb и типы эффектов, не экспонируемые в LÖVE 11.4, не реализованы.
- **Фиксированное окно 640×360.** Resizable/fullscreen и high-DPI не
  реализованы; окно совпадает с nHD-экраном C6-01.
- **Нет экранной клавиатуры / текстового ввода** для `love.textinput`.
- **Буфер обмена локален для процесса**, не общий с другими приложениями.
- **`love.system.vibrate`** требует включённой вибрации в активном профиле
  телефона; если профили недоступны (например, нет SIM) или вибрация выключена,
  Symbian возвращает `KErrAccessDenied` — порт пишет ошибку в лог и продолжает
  работу.
- **Подпись**: получаемый SISX самоподписанный, не Symbian Signed.

## Структура репозитория

```
platform/symbian/           Платформенный слой Symbian^3
  symbian_container.*       UI-приложение Symbian, EGL/GLES2, CPeriodic, логи, ввод
  symbian_appui.*, symbian_app.*, symbian_document.*
  sdl_symbian_shim.*        Минимальный SDL2-шим (видео/GL/события/таймер/потоки/джойстик/system)
  love_symbian_main.cpp     Пошаговый lua_resume() для love.boot / love.run
  love_audio_symbian.cpp    OpenAL 1.1 + ALC + EFX шим, программный микшер, MDA-вывод и захват
  love_mp3_symbian.cpp      Мини-API mpg123 поверх dr_mp3
  love_system_symbian.cpp   Вибрация через CHWRMVibra
  openal/AL/                Минимальные заголовки OpenAL 1.1 + EFX (al.h, alc.h, alext.h, efx.h)
  mp3/, mpg123/             dr_mp3 и заголовок mpg123-совместимого слоя
  stl_compat/               Оверлей STLport (emplace_back, data(), initializer_list)
  shims/alloca.h            Шим alloca()
  sis/                      Пакет SISX, ресурсы, иконка
  demo/                     Демо и Lua-самотест с тестовыми медиафайлами
thirdparty/                 Вендоренные исходники для Symbian-сборки
  freetype/ zlib/ libogg/ libvorbis/ libtheora/ libmodplug/ lua-5.1.5/ SDL2-headers/
Makefile.symbian            Сборка под Symbian через GNU make
build-symbian-linux.sh      Полный цикл: сборка, ресурсы, упаковка, подпись
```

Правки ядра LÖVE ограничены файлами
`src/common/{config.h,Object.*,Variant.cpp,deprecation.cpp,memory.cpp,runtime.cpp,types.cpp}`,
`src/libraries/physfs/physfs_platform_*`, STLport-совместимостью в
`src/modules/{font,graphics,event,audio/openal,image,thread,window}`,
`src/modules/graphics/opengl/Canvas.cpp` (чтение RGBA4/RGB5A1/RGB565),
`src/modules/video/theora/*` (STLport без `std::function`),
`src/modules/system/System.cpp` (вибрация) и `src/modules/timer/Timer.cpp`.
Посмотреть их можно командой `git diff 11.4..symbian-11.4 -- src/`.

## Сборка

### Что нужно

Сборка кросс-компиляцией с Linux x86-64; нужен готовый Symbian-тулчейн.
Все переносимые сторонние исходники лежат в репозитории, но Symbian SDK и
инструменты в него не входят.

1. **Symbian^3 SDK** (`EPOCROOT`) с деревом `epoc32/` (заголовки, библиотеки
   ARMv5). Проверено на Symbian^3 SDK.
2. **Кросс-компилятор GCC 12.1.0 для Symbian**
   (`arm-none-symbianelf-gcc` / `arm-none-symbianelf-g++`) в каталоге `TC`.
3. **Хост-инструменты GnuPoc** (`GNU_TOOLS`): `elf2e32`, `rcomp`, `mifconv`,
   `makesis`, `signsis` (и опционально `makekeys`).
4. **Самоподписанный сертификат и ключ**, которые принимает `signsis`.
   `makesis`/`signsis` из GnuPoc линкуются с `libcrypto.so.1.1`; если на хосте
   её нет, `build-symbian-linux.sh` автоматически перезапускается внутри
   `distrobox`-контейнера (по умолчанию `SymbianSDK`), если `distrobox`
   установлен. Иначе установите библиотеку или запускайте скрипт в окружении,
   где она есть.
5. `make`, `bash` и хост-компилятор C/C++ для `elf2e32`/`signsis` — вся
   компиляция для телефона идёт кросс-компилятором.

Системные FreeType/zlib/ogg/vorbis/theora/libmodplug не нужны: они собираются
из `thirdparty/`.

### Переменные окружения

Значения по умолчанию соответствуют эталонному окружению `~/symbian-godot` и
переопределяются:

| Переменная | По умолчанию | Назначение |
| --- | --- | --- |
| `EPOCROOT` | `~/symbian-godot/symbian-sdks/symbian3` | Корень Symbian^3 SDK (`epoc32/`) |
| `TC` | `~/symbian-godot/gcc-builds/gcc-12.1.0/bin` | Каталог с `arm-none-symbianelf-gcc/g++` |
| `GNU_TOOLS` | `~/symbian-godot/arm-gcce-4.6.3/bin` | Каталог с `elf2e32`, `rcomp`, `mifconv`, `makesis`, `signsis` |
| `KEYS` | `~/symbian-godot/symbian-keys` | Каталог с `testcert.cer` и `testkey.key` |
| `CERT` | `$KEYS/testcert.cer` | Сертификат для подписи |
| `KEY` | `$KEYS/testkey.key` | Приватный ключ для подписи |
| `OUT` | `build/output` | Куда копировать готовые `.sisx`/`.sis` |
| `JOBS` | `4` | Число параллельных заданий `make` |
| `SYMBIAN_DISTROBOX` | `SymbianSDK` | Контейнер distrobox при отсутствии `libcrypto.so.1.1` |

### Ключ для подписи

Сертификат и ключ в репозиторий не коммитятся.  Можно сгенерировать новую
самоподписанную пару, например утилитой SDK `makekeys`:

```bash
mkdir -p ~/symbian-godot/symbian-keys
~/symbian-godot/arm-gcce-4.6.3/bin/makekeys -cert -len 1024 -expdays 3650 \
    ~/symbian-godot/symbian-keys/testkey.key \
    ~/symbian-godot/symbian-keys/testcert.cer
```

или указать в `CERT`/`KEY` существующую самоподписанную пару, которую принимает
`signsis` (в эталонном окружении использовалась самоподписанная PEM-пара).

SISX запрашивает user-grantable capabilities
`LocalServices`, `ReadUserData`, `UserEnvironment`, `WriteUserData` и
`NetworkServices`; `UserEnvironment` нужна для записи с микрофона.

### Сборка

```bash
./build-symbian-linux.sh
```

Скрипт:

1. запускает `make -f Makefile.symbian -j4 all` → `build/bin/love.exe.sym`;
2. конвертирует ELF в Symbian E32-исполняемый файл `build/bin/love.exe`
   (UID `0xA0060D08`, soft-float, ARMv5T);
3. компилирует ресурсы Symbian (`love.rsc`, `love_reg.rsc`) и иконку;
4. упаковывает `platform/symbian/sis/love.pkg` в `build/bin/love.sis`;
5. подписывает через `signsis` в `build/bin/love-symbian.sisx` и копирует
   `.sisx`/`.sis` в `$OUT`.

Результаты:

- `build/bin/love.exe` — E32-исполняемый файл;
- `build/bin/love-symbian.sisx` — подписанный установочный пакет;
- `$OUT/love-symbian.sisx` (по умолчанию `build/output/love-symbian.sisx`);
- `$OUT/love-symbian.sis` — неподписанный пакет.

Пересобрать только C/C++ после правок LÖVE или `platform/symbian`:

```bash
make -f Makefile.symbian -j4 all
```

### Как запустить свою игру

Пакет устанавливает Lua-файлы из `platform/symbian/demo/` в
`C:\Data\Others\Love\`, и приложение работает с этим каталогом как рабочим.
Замените файлы, перечисленные в `platform/symbian/sis/love.pkg` (или добавьте
свои `.lua`/ассеты туда и в `.pkg`) и пересоберите пакет.

## Установка и логи

1. Скопируйте `love-symbian.sisx` на телефон и установите (может потребоваться
   разрешить установку непроверенных/самоподписанных приложений).
2. Запустите **LOVE Symbian**.
3. Логи пишутся в приватный каталог приложения:
   - `/Private/a0060d08/stdout.txt` — вывод Lua `print`, строки `[selftest]`,
     трейсбеки Lua;
   - `/Private/a0060d08/stderr.txt` — C/C++-диагностика: EGL/GL, список
     `GL_EXTENSIONS`, статус открытия аудио, ошибки capture/вибрации.

При подключении телефона в режиме mass storage те же файлы видны как
`<mount>/Private/a0060d08/`.

### Демо и самотест

`love.load()` прогоняет самотест по `love.system`, `love.joystick`,
`love.image`, `love.sound`/`love.audio` (WAV/OGG/FLAC/MP3/ModPlug, EFX,
воспроизведение, запись), `love.thread`, `love.physics`, `love.graphics`
(чтение canvas/FBO, компиляция шейдера) и `love.video`.  В `stdout.txt`
пишутся строки `[selftest] PASS ...` / `FAIL ...`.  Затем демо показывает
прыгающий шарик Box2D, движущийся прямоугольник и маленькое Theora-видео в
углу; тап по экрану меняет цвет фона и проигрывает chime с эхом.

Тест микрофона (`audio.recordingDevice`) пишет 0.4 с в 44.1 кГц mono.  Это
самая новая подсистема и экспериментальная проверка; остальные самотесты
подтверждены на Nokia C6-01.

## Заметки об архитектуре

- **Точка входа / цикл кадров**: UI-приложение Symbian (`CAknApplication` +
  `CAknDocument` + `CAknAppUi`) создаёт EGL-поверхность окна 640×360 и контекст
  OpenGL ES 2.  Lua-корутина `love.boot`/`love.run` возобновляется раз в тик
  `CPeriodic` (16 мс) в UI-потоке; каждый кадр делает yield обратно в
  таймер-колбэк.  Отдельного рендер-потока нет.
- **GLES2**: `libGLESv2` слинкована напрямую; ядро резолвится через таблицу
  функций в `sdl_symbian_shim.cpp`, расширения — через `eglGetProcAddress`.
  Компиляция шейдеров идёт без glslang, проверяется драйвером VideoCore.
  `glBindFramebuffer` отображает ES 3.0/desktop-таргеты
  `GL_DRAW_FRAMEBUFFER`/`GL_READ_FRAMEBUFFER` в `GL_FRAMEBUFFER`.
- **SDL2-шим**: реализована только нужная LÖVE поверхность SDL2 (окно,
  GL-контекст/резолв процедур, события, таймеры, потоки, мьютексы/condvar,
  заглушки джойстика, буфер обмена, power).  `TPointerEvent` превращается в
  mouse- и single-touch-события.
- **Lua**: встроена Lua 5.1.5 вместо LuaJIT; включены Lua 5.3-совместимые
  модули LÖVE (`utf8`, string pack).  Используется STLport из Symbian SDK с
  небольшими оверлеями в `platform/symbian/stl_compat/`.
- **Потоки**: Symbian `libpthread` даёт pthread/mutex/condvar.  Счётчик ссылок
  `Object` использует `User::LockedInc/Dec`, так как источники могут
  удерживаться/освобождаться из UI-, аудио- и Lua-потоков.
- **Аудиовыход**: OpenAL/ALC реализован программным микшером поверх
  `CMdaAudioOutputStream` (44.1 кГц stereo PCM16).  В очереди всегда один
  буфер 1024 кадра через `WriteL()`; следующий уходит из
  `MaoscBufferCopied()`.  EFX-эффекты и фильтры считаются в микшере.
- **Аудиовход**: `alcCapture*` эмулируется через `CMdaAudioInputStream` (mono
  PCM16 на ближайшей частоте MDA, линейный ресемплинг к запрошенной частоте при
  необходимости, кольцевой буфер на 8 секунд, конвертация в запрошенные
  каналы/битность).
- **Видео**: декодирование Theora через libtheora в рабочем потоке LÖVE и
  YUV-шейдер; `OggDemuxer`/`TheoraVideoStream` адаптированы под STLport без
  `std::function`.
- **Флаги сборки**: `-msoft-float -mthumb -mapcs -mthumb-interwork -march=armv5t`;
  `FLACDecoder.cpp` собирается с `-marm`, потому что dr_flac использует
  inline ARM-инструкции `CLZ`, которые нельзя закодировать в Thumb-1.

## Сторонние компоненты

Новые компоненты, добавленные в репозиторий для Symbian-порта (лицензии
разрешают распространение; тексты лицензий лежат в соответствующих каталогах):

| Компонент | Каталог | Лицензия |
| --- | --- | --- |
| Lua 5.1.5 | `thirdparty/lua-5.1.5/` | MIT |
| libmodplug | `thirdparty/libmodplug/` | Public domain |
| FreeType | `thirdparty/freetype/` | FreeType License / GPLv2 (двойная) |
| zlib | `thirdparty/zlib/` | zlib License |
| libogg, libvorbis | `thirdparty/libogg/`, `thirdparty/libvorbis/` | BSD-style |
| libtheora | `thirdparty/libtheora/` | BSD-style |
| Заголовки SDL2 (из SDL2-symbianrevive) | `thirdparty/SDL2-headers/` | zlib License |
| dr_mp3 (в `love_mp3_symbian.cpp`) | `platform/symbian/mp3/` | Public domain / MIT-0 |
| EFX API (`efx.h`) | `platform/symbian/openal/AL/` | Public domain (Unlicense) |

Остальные встроенные библиотеки LÖVE (Box2D, PhysFS, lodepng, dr_flac, Wuff,
ddsparse, xxHash, LZ4 и др.) покрыты апстрим-файлом `license.txt`.

## Лицензия

LÖVE распространяется под zlib-лицензией; см. [license.txt](license.txt).

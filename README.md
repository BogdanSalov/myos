# MyOS

Навчальна операційна система для **x86_64** з власним ядром на C. Стартує лише через **UEFI**: з образу диска в QEMU або з флешки на справжньому ПК.

- **Ядро:** кілька процесорів, об'єкти з handle і правами (канали, події, спільна пам'ять, порти), а поверх них — сумісність з Linux: системні виклики, `fork`, потоки, сигнали, термінали.
- **Обладнання:** SATA (AHCI), NVMe, USB 3 (флешки, миші), PS/2, Intel HD Audio, мережа Intel e1000 і Realtek RTL8168, Wi-Fi MediaTek MT7921.
- **Файлові системи:** FAT12/16/32, ext4, tmpfs.
- **Мережа:** TCP, UDP, DHCP, DNS, HTTPS, Wi-Fi WPA2.
- **Робочий стіл:** композитор, панель і меню «Пуск», Files, Text Editor, музичний і відеопрогравач, термінал.
- **Програми:** C-бібліотека musl, C++ (libc++), curl, Git, FFmpeg.

Зміст: [швидкий старт](#швидкий-старт) · [збирання](#збирання) · [QEMU і мережа](#qemu-і-мережа) · [флешка](#флешка) · [параметри ядра](#параметри-ядра) · [тести](#тести) · [користування](#користування) · [налаштування](#налаштування) · [розробка програм](#розробка-програм) · [чужий код](#чужий-код) · [драйвери](#драйвери-в-просторі-користувача) · [будова](#будова)

Історія змін — [FIXES.md](FIXES.md), відкриті питання й обмеження — [TODO.md](TODO.md).

## Швидкий старт

Fedora:

```bash
sudo dnf install clang lld llvm make nasm util-linux dosfstools mtools rsync \
    git curl xz cmake qemu-system-x86 edk2-ovmf
```

Debian, Ubuntu: `clang lld llvm make nasm mtools dosfstools fdisk rsync git curl xz-utils cmake qemu-system-x86 ovmf`.

Для EFI-завантажувача потрібен Rust 1.100.1 або новіший з ціллю `rustup target add x86_64-unknown-uefi`.

```bash
make -j4      # ядро, програми й образ build/myos.img
make run      # запуск у QEMU
```

Запускайте `make` без `sudo`. Перша збірка завантажує чужі бібліотеки й показує для кожної, скільки вже є, швидкість і скільки лишилося; далі інтернет не потрібен. На робочому столі ви — користувач `user`; текстові консолі — Ctrl+Alt+F1…F6, вхід як `root` або `user` без пароля.

## Збирання

| Команда | Що робить |
|---|---|
| `make` | ядро, програми й `build/myos.img` |
| `make build` | лише ядро й програми |
| `make run`, `make qemu` | образ у QEMU |
| `make qemu-debug` | те саме з GDB на порту 1234 і журналом переривань `build/qemu-debug.log` |
| `make test` | тести, див. [нижче](#тести) |
| `make usb-init`, `make usb` | підготувати й оновити [флешку](#флешка) |
| `make boot-install`, `make boot-remove` | зробити меню завантаження [головним на цьому ПК](#замість-grub) і скасувати це |
| `make ffmpeg` | один раз: FFmpeg і Video Player, див. [FFmpeg](#ffmpeg) |
| `make clean` | прибрати `build/`; завантажене в `external/` лишається |

`make V=1` показує повні команди. Будь-яке попередження компілятора — помилка. Якщо встановлено `ccache`, збірка користується ним сама (`make CCACHE=` — без нього).

Усе збирає LLVM, GCC не підтримується. Досить Clang 18; програми на C++ потребують 21, зі старішим система збереться без них. Параметри зберігаються в `build/config/`:

```bash
sh tools/configure.sh --llvm -21               # clang-21, ld.lld-21...
sh tools/configure.sh --llvm /opt/llvm/bin/    # LLVM з іншої теки
sh tools/configure.sh --image-fs ext4          # корінь образу й нових флешок — ext4
sh tools/configure.sh --cflags -O1             # додати прапорці після типового -O2
sh tools/configure.sh --refresh --image-size 1024   # змінити одне, решту лишити
```

`make IMAGE_SIZE=1024` міняє розмір образу (типово 512 МіБ) на один раз.

**Образ** має таблицю GPT і два розділи: `MYOSEFI` (ESP, 64 МіБ: завантажувач, ядро, `BOOT.CFG`) і `MYOSROOT` (корінь системи). Заглянути в нього:

```bash
mdir -i build/myos.img@@1M ::/EFI/MyOS     # ESP
mdir -i build/myos.img@@65M ::             # корінь у FAT32
sudo losetup --find --show --partscan build/myos.img    # змонтувати в Linux; QEMU має бути зупинено
```

## QEMU і мережа

`make run` приймає змінні: `QEMU_ACCEL=kvm` (типово емуляція `tcg`), `QEMU_DISPLAY=none`, `MEM=2G`, `SMP_CORES=4`, `SMP_THREADS=2`, `BOOT_ARGS="..."` ([параметри ядра](#параметри-ядра)). Журнал ядра йде в термінал через COM1.

Типова мережа QEMU дає інтернет без налаштувань. Щоб гостя було видно з Linux, потрібен tap:

```bash
make tap-nat              # після кожного перезавантаження Linux: tap0, NAT, а з dnsmasq — DHCP і DNS
make run QEMU_NET=tap     # гість 192.168.56.2, хост 192.168.56.1
make run QEMU_NET=tap NET_IP=dhcp
```

Інші адреси: `TAP`, `NET_IP`, `NET_GW`, `NET_DEV` — однакові для обох команд.

## Флешка

```bash
make usb-init                  # один раз; стирає флешку після введеного yes
make usb-init DEV=/dev/sdb     # якщо флешок кілька
make usb-init USB_FS=ext4      # корінь в ext4 замість FAT32 (від 128 МіБ)
make usb                       # оновити: копіює лише змінене
```

- Береться лише USB- або знімний диск і ніколи — диск, з якого працює ваш Linux. З флешки зникає все.
- `make usb` лишає ваші облікові записи, мережі Wi-Fi, налаштування й додані програми. Стару структуру тек переводить на нову сам.
- На ext4 власником файлів стає користувач, який запустив команду. Перейти між FAT32 і ext4 можна лише новим `make usb-init`.
- Файлова система на флешці — коренева: зміни на ній лишаються. Диски цього ПК видно в `/mnt`.
- Завантажувач не підписано, тож **Secure Boot треба вимкнути**.

Якщо ПК зависає чи перезавантажується, увімкніть покроковий вивід: `make usb BOOT_ARGS="bootdebug nosmp"`. Останній рядок на екрані покаже, де зупинився старт.

## Меню завантаження

Завантажувач показує меню, якщо на ПК є ще якась система: MyOS, інші системи, налаштування прошивки. Стрілки вибирають, Enter запускає, `E` змінює параметри на один раз, будь-яка клавіша зупиняє відлік (5 с, потім стартує MyOS). Коли вибирати немає з чого, MyOS стартує одразу; меню тоді відкриває Esc або пробіл, натиснуті до старту завантажувача.

- **Linux і Windows** беруться зі списку завантаження самої UEFI (його видно в `efibootmgr`) і запускаються засобами прошивки, без UBS. Fedora стартує через свій shim і GRUB. Список прошивки меню не змінює.
- **Ядра Linux на розділах FAT** з'являються самі, найновіше першим: меню читає стандартні записи `loader/entries`, які дистрибутив створює для кожного ядра.
- **Windows з BitLocker** запускає сама прошивка після перезавантаження: інакше Windows попросила б ключ відновлення.

Налаштування — у файлі `EFI/MyOS/MENU.CFG` на розділі `MYOSEFI`; він необов'язковий, і `make usb` його не чіпає:

```ini
# Секунди; 0 — без меню, -1 — чекати клавіші
timeout=10
# Назва пункту або її початок із зірочкою; типово перший пункт
default=Fedora*

# MyOS з додатковими параметрами ядра
[MyOS, one CPU]
options=nosmp bootdebug

# Ядро Linux напряму, 5.8 або новіше; рядків initrd може бути кілька
[Linux]
linux=/vmlinuz
initrd=/initramfs.img
options=root=/dev/sda2 ro

# Будь-яка інша програма EFI
[Shell]
efi=/EFI/tools/shell.efi
```

Файли шукаються спершу поруч із завантажувачем, далі на всіх розділах, які читає прошивка, тобто на FAT.

### Замість GRUB

```bash
make boot-install    # меню — перше в списку UEFI цього ПК
make boot-remove     # повернути як було
```

Потрібні `efibootmgr` і вимкнений Secure Boot. Обидві команди показують, що саме зроблять, і чекають на `yes`. На EFI-розділ диска копіюється лише завантажувач (`EFI/MyOS/MYOSX64.EFI`) і, якщо його ще немає, `MENU.CFG`, де типовою лишається нинішня система. Сама MyOS живе на флешці й з'являється в меню, коли флешку вставлено. GRUB, Windows та їхні записи лишаються: якщо меню підведе, їх можна вибрати в меню завантаження прошивки. Після змін у завантажувачі повторіть `make boot-install`.

Деякі прошивки під час кожного старту самі пересувають запис меню вниз. Тоді меню щоразу просить прошивку почати з нього й наступного разу (`BootNext`). Якщо один раз запустити іншу систему повз меню, цей ланцюжок перерветься; відновлює його `make boot-install`. Надійніше підняти `MyOS boot menu` на перше місце в налаштуваннях самої прошивки, якщо вона це дозволяє.

Fedora і тоді стартує через свій GRUB, бо її ядра лежать у `/boot` на ext4. Щоб меню запускало їх напряму, вони мають бути на EFI-розділі. Один раз, у Fedora, запущеній через GRUB:

```bash
df -h /boot/efi      # кожне ядро з initramfs займає орієнтовно 100 МБ
sed 's/BOOT_IMAGE=[^ ]* *//' /proc/cmdline | sudo tee /etc/kernel/cmdline
printf 'BOOT_ROOT=/boot/efi\nlayout=bls\n' | sudo tee /etc/kernel/install.conf
sudo kernel-install add-all
```

Далі кожне оновлення ядра саме додає пункт у меню. Але нові ядра вже не потрапляють у `/boot`, тож GRUB бачитиме лише старі, доки оновлення їх не приберуть. Щоб повернутися, видаліть `/etc/kernel/install.conf` і з `/boot/efi` теку `loader/entries` та теку, названу як вміст `/etc/machine-id`, а тоді виконайте `sudo kernel-install add-all` ще раз. На Fedora ці кроки ще не перевірено.

## Параметри ядра

Передаються через `BOOT_ARGS` (до 255 символів) для `make`, `make run` і `make usb`.

| Параметр | Що робить |
|---|---|
| `root=sda`, `nvme0`, `usb0`, `sda2`, `UUID=…`, `tmpfs` | кореневий диск, том ext4 або без диска; типово — перший диск з `/system/bin/sh` |
| `init=<програма>` | інша перша програма, наприклад `init=sh` |
| `single`, `console`, `graphical` | режим `init`: лише оболонка, текстові консолі, робочий стіл |
| `loglevel=0…7`, `debug`, `quiet` | які повідомлення ядра видно на екрані; повний журнал — у `dmesg` і на COM1 |
| `ip=адреса[/довжина]`, `gw=адреса` | адреса першої картки; ще `ip=dhcp`, `off`, `qemu`. Типово: DHCP на справжньому ПК, `10.0.2.15` у віртуальній машині |
| `nosmp`, `maxcpus=N`, `noirqbalance` | кількість процесорів; усі переривання пристроїв на першому |
| `clocksource=tsc`, `hpet`, `pmtimer`; `timer=deadline`, `oneshot` | джерело часу й таймер подій |
| `x2apic`, `nox2apic`, `nowatchdog` | режим локального APIC; без NMI watchdog |
| `nousb`, `usbhid=boot` | без USB; простий протокол для мишей, що поводяться дивно |
| `userdrv=8086:10d3[,…]` | лишити пристрої PCI драйверам у просторі користувача |
| `random.trust_cpu=off` | не зараховувати RDRAND і RDSEED як ентропію |
| `wifi_country=UA`, `wifisim` | правила радіо для MT7921; імітація Wi-Fi в QEMU |
| `hda_route`, `hda_test_tone` | підготувати звук під час старту; пробний сигнал |
| `bootdebug[=мс]`, `crashtest=stack`, `lockup`, `spinlock`, `tsc`, `tscfail`, `early` | діагностика старту; перевірка самої діагностики |

Слова, яких ядро не знає, і все після `--` отримує `init` як аргументи, а невідомі `назва=значення` — як змінні середовища.

## Тести

```bash
make test                            # systest: усі підсистеми, близько 20 с
make test T=memtest                  # одна програма
make test T="objtest:ports fstest"   # лише групу ports з першої
make test T="net tls"                # окремі сценарії
make test T=all                      # усе разом з робочим столом, мережею, USB і перевірками без QEMU
make test CPUS=4 JOBS=2              # процесорів у systest; скільки займати на цьому ПК
```

Швидкість файлів і дисків: `python3 test/fsbench.py --fs ext4 --disk nvme` (це не тест; `--json` зберігає результат, `--compare` порівнює з ним).

Список сценаріїв — у `test/run.py`, повний вивід — у `build/test/<назва>.txt`. Ті самі програми є в MyOS (`/system/tests`): `systest`, `systest -devtest`, `memtest mmap,shm`.

| Програма | Що перевіряє |
|---|---|
| `fstest` | файли, посилання, монтування, канали, `poll` |
| `proctest` | `spawn`, `fork`, `exec`, сигнали, ABI системних викликів, init |
| `threadtest` | потоки, TLS, futex |
| `schedtest` | годинники, таймери, планувальник |
| `memtest` | `brk`, `mmap`, спільна пам'ять |
| `ttytest` | термінали, консоль, розкладки |
| `socktest` | AF_UNIX, TCP, UDP, ping, керування мережею |
| `objtest` | handle, канали, VMO, порти, процеси, суб'єкти, реєстр служб |
| `devtest` | PCI, екран, ввід, драйвери у просторі користувача, звук |
| `libtest` | програми на musl і C++ |

## Користування

### Робочий стіл

Панель унизу: START з пошуком програм, кнопки вікон (клік показує або згортає, середня кнопка закриває), мережа, розкладка, гучність, годинник. Alt+Tab перемикає вікна, Alt+F4 закриває, Ctrl+Alt+Backspace завершує сеанс.

Значки — це вміст теки `~/Desktop`; їх можна перетягувати, місця запам'ятовуються. Ярлик — файл `.desktop`:

```ini
[Desktop Entry]
Type=Application
Exec=/apps/term/term
```

Для файла чи теки — `Type=Link` і `URL=/home/user/Documents`. Подвійний клік, команда `open <шлях>` і шлях, набраний у меню START, відкривають файл однаково: програмою, у чиєму `.desktop` є це розширення.

| Програма | Коротко |
|---|---|
| **Files** (`fileman`) | список сам оновлюється, коли в теці щось змінилося; копіювання й перенесення у фоні, F2 — нове ім'я, Del — видалити без кошика, Alt+Enter — властивості. Архіви ZIP, 7z, TAR (gz, zst, xz, bz2) створює й розпаковує, RAR — лише розпаковує; кожен архів — у нову теку |
| **Text Editor** (`textedit`) | текст UTF-8, номери рядків, Ctrl+O/S/Shift+S/N |
| **Music Player** (`music`) | WAV, MP3, FLAC, списки M3U, еквалайзер, медіаклавіші; пам'ятає місце й чергу |
| **Video Player** (`video`) | після `make ffmpeg`. F — на весь екран, A і S — доріжки звуку й субтитрів, PgUp/PgDn — сусідні файли; субтитри поруч із фільмом знаходить сам |
| **PNG Viewer** (`pngview`), **Process Monitor** (`procmon`) | зображення; процеси, потоки, handle, об'єкти ядра |
| **Terminal** (`term`) | Ctrl+Shift+C/V — копіювати й вставити, Shift+PgUp/PgDn — прокрутка |

- **Буфер обміну** один на всі програми: Ctrl+C/X/V, Ctrl+Insert, Shift+Insert або права кнопка. Написи у вікнах теж можна виділити й скопіювати.
- **Знімок екрана:** Print Screen — весь екран, Shift+Print Screen — область. Файли — у `~/Pictures`; у терміналі — `screenshot [-a] [файл.png]`.
- **Клавіатура:** англійська й українська розкладки, перемикання Alt+Shift або кліком по «EN/UA». Правий Alt дає `§ ₴ « » — ’` та інше. Комбінації з Ctrl працюють у будь-якій розкладці.
- **Fn-клавіші:** гучність і медіаклавіші діють усюди на робочому столі. Що надсилає клавіша, покаже `evtest` від `root`.

### Консолі й оболонка

Ctrl+Alt+F1…F6 — текстові консолі зі своїм входом кожна, Ctrl+Alt+F7 — робочий стіл. Shift+PgUp/PgDn або колесо прокручують назад. Без екрана вхід працює на послідовному порту.

Оболонка `sh` має конвеєри `a | b`, перенаправлення `>`, `>>`, `<`, `2>`, `2>&1`, фон `&`, змінні `NAME=value`, `export`, `$NAME`, `$?`, історію й редагування рядка. Немає `;`, `&&`, `||` і скриптів. Вбудовані команди показує `help`, зокрема `cd`, `jobs`, `history`, `halt`, `reboot`.

| Команди | Для чого |
|---|---|
| `ls -l`, `cat`, `head`, `grep`, `wc`, `hexdump`, `mkdir`, `rm`, `touch`, `ln -s`, `write`, `append`, `editor` | файли й текст |
| `mount sda2 /mnt/x`, `umount` | диски; без аргументів `mount` показує змонтоване |
| `proc -l`, `kill`, `time`, `meminfo`, `cpuinfo`, `uptime`, `date`, `dmesg` | процеси й стан системи |
| `handles [pid]`, `handles -o`, `lsdev`, `lspci -v`, `acpi` | об'єкти ядра, пристрої (і USB), таблиці ACPI |
| `diag`, `diag waits -s`, `diag leaks`, `diag time`, `diag latency`, `diag drivers` | що не так із системою: див. «Дані про систему» |
| `ifconfig`, `route`, `ping`, `host`, `netstat`, `nc`, `wifi`, `wget`, `curl`, `git` | мережа |
| `id`, `su`, `passwd`, `useradd`, `userdel` | користувачі |
| `pcmplay`, `ffmpeg`, `ffprobe` | звук і відео |

### Файли й диски

На `/` змонтовано кореневий диск, решта — всередині: `/proc`, `/dev`, `/tmp` (у пам'яті), інші диски — у `/mnt/<диск>`, кожен том ext4 — у `/mnt/<розділ>`. Флешка з'являється в `/mnt/usbN` сама.

| Тека | Що в ній |
|---|---|
| `/system/core`, `/system/services` | init, вхід, оболонка робочого столу; служби |
| `/system/bin`, `/system/tests`, `/system/libs` | команди, тести, спільні бібліотеки |
| `/system/drivers/<назва>` | драйвери у просторі користувача |
| `/apps/<назва>` | програма з вікном і її `.desktop` |
| `/config/<назва>` | налаштування програми |
| `/assets` | шпалери та шрифти |

**ext4** читається й пишеться, з журналом. Якщо Linux не відмонтував том (вимкнули живлення або систему приспано), він доступний лише для читання. Переконайтеся, що той Linux не приспаний, і виконайте `umount /mnt/sda2` та `mount sda2 /mnt/sda2`.

### Мережа

Усе налаштовує служба `netd`: адреси, DHCP, DNS, маршрути, Wi-Fi. Дротова картка отримує адресу сама.

```
ifconfig                                    # інтерфейси; -a — ще й статистика й оренда DHCP
ifconfig eth0 10.0.2.20/24 gw 10.0.2.2      # стала адреса; dhcp — знову автоматично
wifi connect <мережа> [пароль]              # пароль запам'ятовується; wifi saved, wifi forget
host example.com
netstat -t                                  # -u, -n, -i, -r, -s — інші розділи
```

Те саме для Wi-Fi робить аплет мережі на панелі. До збережених мереж система підключається сама; «Disconnect» вимикає це до наступного підключення вручну. Підтримується лише WPA2-PSK.

`wget` і `curl` перевіряють сертифікати, тож годинник ПК має йти правильно, за UTC.

### Користувачі

| Роль | Файли | Що ще може |
|---|---|---|
| `system` (`root`) | усе | усе |
| `admin` (`user`) | читає систему, змінює свою домівку, `/tmp` і `/mnt` | мережа, вимкнення |
| `user` | те саме, але `/mnt` лише читає | — |

Нові облікові записи `root` і `user` не мають пароля: у такий запис можна ввійти лише на консолі, а через `su` — ні. Пароль ставить `passwd`. Паролі, збережені мережі, сирі диски й файли чужих домівок читає лише `system`; `sudo` немає, є `su`.

## Налаштування

| Файл | Що в ньому |
|---|---|
| `/config/init/init.cfg` | що запускає система; `boot_profile = graphical` або `console`. Опис формату — на початку файла |
| `/config/netd/dns.cfg`, `online.cfg` | сервери DNS; адреси для перевірки інтернету (`off` вимикає) |
| `/config/netd/hosts` | свої імена хостів (для програм на musl) |
| `/config/input/keyboard.cfg` | розкладки, клавіші перемикання, Num Lock |
| `/config/shell/shell.cfg` | `wallpaper=` (PNG або `none`), `desktop_dir=` |
| `/config/fontd`, `/assets/fonts` | шрифти `.ttf` і `.otf` |
| `/config/git/gitconfig` | загальні налаштування Git |

`init -n [режим]` показує, що буде запущено, без запуску. Щоб робочий стіл запускався від іншого користувача, змініть рядок `login -a user compositor` в `init.cfg`.

Шрифти для образу кладуть у `system/core/shell/assets/fonts/`; якщо там порожньо, збірка бере DejaVu з вашої системи.

## Розробка програм

### Програма в дереві

Програма з вікном — тека `apps/<назва>/` з трьома файлами. `build.mk`:

```make
PROGRAMS += apps/hello/hello
$(BIN)/apps/hello/hello: $(MUSL_OBJ)/apps/hello/hello.o $(ULIB)/libgui.so
```

`hello.desktop` з `X-MyOS-Windowed=true` (інакше програми не буде в меню; `X-MyOS-Extensions=txt;md;` — які файли вона відкриває) і `hello.c`:

```c
#include <gui.h>

int main(void) {
    gui_event_t ev;
    if(gui_connect() < 0)
        return 1;
    gui_window_t *win = gui_create("Hello", 320, 200, 0);
    if(!win)
        return 1;
    gui_fill(win, 0, 0, 320, 200, 0x202830);
    gui_text(win, 20, 20, "Привіт!", 0xFFFFFF, 1);
    gui_damage(win, 0, 0, 320, 200);
    while(gui_event(&ev, -1) >= 0 && ev.type != GUI_CLOSE)
        ;
    gui_disconnect();
    return 0;
}
```

Нова команда — файл `system/bin/coreutils/<назва>.c` і назва в `COREUTILS` у `build.mk` поруч. Програма на C++ — `.cpp` і `CXX_PROGRAMS` замість `PROGRAMS`.

### Програма поза деревом

`build/musl/musl-clang` — той самий clang з заголовками, бібліотеками й лінкером MyOS:

```bash
CC=build/musl/musl-clang
$CC -O2 prog.c -o prog                     # спільні бібліотеки з /system/libs
$CC -static-pie -fPIE -O2 prog.c -o prog   # усе всередині
$CC -O2 -I lib/libsys/include prog.c -L build/rootfs/system/libs -lsys -o prog
build/musl/musl-clang++ -O2 prog.cpp -o prog
```

Для чужих проєктів цього досить у `CC` і `CXX`; `-lz`, `-lpng16`, `-lfreetype`, `-lcurl`, `-larchive`, `-lmbedtls` працюють без додаткових шляхів. Для `pkg-config` задайте `PKG_CONFIG_LIBDIR=$PWD/build/musl/sysroot/usr/lib/pkgconfig` і `PKG_CONFIG_SYSROOT_DIR=$PWD/build/musl/sysroot`. Готову програму кладуть у `/apps/<назва>/<назва>`.

Програми отримують те саме, що в Linux: системні виклики, стек, сигнали, `epoll`, `mmap`, pthread. На що зважати:

- немає `/etc`, `/lib` і `/bin/sh`: musl бере імена, користувачів і час з `/config`, бібліотеки — з `/system/libs`, `system()` запускає `/system/bin/sh`;
- доступ до файлів вирішують правила користувача, а не `chmod`; посилання є лише на ext4;
- невідомий системний виклик видно в `dmesg`; решта відмінностей — у [TODO.md](TODO.md).

### Бібліотеки

Опис кожної — в її заголовку (`lib/<назва>/include/`).

| Бібліотека | Для чого |
|---|---|
| `libsys` (`libsys.h`) | об'єкти ядра: власний API системи |
| `libgui` (`gui.h`, `gui_widget.h`, `gui_controls.h`...) | вікна, віджети, меню, діалоги, текст |
| `libmyos` (`myos.h`) | чого немає в musl: `spawn`, читання клавіш термінала |
| `libnetd` (`net/netd_client.h`) | стан мережі, DNS, Wi-Fi, події |
| `libtls` (`tls.h`) | клієнт TLS 1.2 і 1.3 |
| `libaudio` (`audio_stream.h`), `libmedia` (`media.h`) | потік звуку; читання WAV, MP3, FLAC |
| `libimage` (`image.h`), `libclipboard` (`clipboard.h`), `libapp` (`app.h`) | PNG; буфер обміну; запуск програм і відкриття файлів |
| `libinput` (`keymap.h`), `libvtscreen` (`vtscreen.h`), `libseat` (`seat.h`) | розкладки; екран термінала; екран і ввід для сеансу |
| `libauth` (`auth.h`) | облікові записи |
| `libdriver`, `libdrvclient` | [драйвери в просторі користувача](#драйвери-в-просторі-користувача) |

### libsys і служби

`libsys` — власний API MyOS. Програма працює з об'єктами ядра через handle; у кожного handle свої права, його можна передати іншій програмі каналом. Функції звуться `mx_<об'єкт>_<дія>`, повертають `mx_status_t` (`MX_OK` або `MX_ERR_*`), результат віддають через останні аргументи. Правила ABI — [lib/libsys/ABI.md](lib/libsys/ABI.md).

| Об'єкт | Для чого |
|---|---|
| канал | повідомлення з байтів і handle між програмами |
| VMO | спільна пам'ять; `mx_vmo_create_child` — копія при записі |
| подія, таймер, лічильник | сигнали, на які можна чекати; подія підписується на зміни інших об'єктів |
| порт | одне очікування на багато об'єктів, зокрема файлів і сокетів (`mx_handle_from_fd`) |
| процес, потік, адресний простір | запуск, очікування, складання процесу частинами |
| суб'єкт | що дозволено програмі |

**Підписатися на події** можна в будь-якого об'єкта одним викликом. Програма називає сигнали, які їй потрібні, а `event` пам'ятає їх, доки вона не подивиться:

```c
mx_event_create(0, &event);
mx_event_subscribe(event, dir, MX_SIGNAL_CHANGED, MX_SIGNAL_USER(0));      // тека: mx_handle_from_fd
mx_event_subscribe(event, system, MX_SIGNAL_MOUNTS, MX_SIGNAL_USER(1));    // диски: mx_system_open
for(;;) {
    mx_object_wait_one(event, MX_SIGNAL_USER_ALL, MX_TIME_INFINITE, &now);
    mx_object_signal(event, now, 0);        // спершу очистити, потім дивитися
    if(now & MX_SIGNAL_USER(0)) read_dir(dir);
    if(now & MX_SIGNAL_USER(1)) read_disks(system);
}
```

| Сигнал | Об'єкт | Коли |
|---|---|---|
| `MX_SIGNAL_CHANGED` | тека | з'явилося, зникло чи змінило назву щось у ній; файл у ній записали й закрили; її саму видалили чи від'єднали |
| `MX_SIGNAL_CHANGED` | файл | змінився вміст, розмір, час або права |
| `MX_SIGNAL_MOUNTS` | система | диск змонтовано або від'єднано |
| `READABLE`, `PEER_CLOSED`, `TERMINATED`, `USER(n)`... | будь-який, що їх має | щоразу, коли сигнал з'являється |

Чого об'єкт не вміє, на те й не підпишеш: `MX_ERR_NOT_SUPPORTED`. Своїм підписникам програма повідомляє так само: ставить `USER(n)` на `event`, handle якого вона їм дала. Решта правил — у `libsys/calls.h`.

**Реєстр служб** тримає `init`. Програма отримує канал до нього під час запуску:

```c
#include <libsys.h>
#include <libsys/svc.h>

mx_handle_t root, svc, client, conn;
mx_svc_root(&root);
mx_svc_register(root, "echo", &svc);       // служба
mx_svc_accept(svc, MX_SEC(1), &conn);      // служба: канал до клієнта
mx_svc_connect(root, "echo", &client);     // клієнт
```

Канал передається далі через `mx_spawn`, `spawn` і `spawnvp`, але губиться після `fork` + `exec`.

**Обмежити програму** може будь-хто, без привілеїв: новий суб'єкт ніколи не дозволяє більше за свого батька.

```c
mx_subject_rule_t rules[] = { { "/", MX_PATH_READ, 0 }, { "/tmp/box", MX_PATH_READ | MX_PATH_WRITE, 0 } };
mx_subject_args_t a = { .rules = rules, .num_rules = 2 };
mx_subject_create(&a, &box);
mx_spawn_as(&s, box, &proc);
```

**Дані про систему** дає `mx_object_query(handle, тема, ...)`: процеси, пам'ять, диски, пристрої, журнал. Теми й структури — у `kernel/include/shared/object_info.h`. `/proc` лишається для програм Linux і має лише їхні файли в їхніх форматах.

Ядро віддає тільки факти, висновки з них робить програма `diag`:

| Команда | Що показує |
|---|---|
| `diag` | огляд: потоки, які вже ніхто не розбудить, і найгірші затримки; код виходу 1, якщо такі потоки є |
| `diag waits [-s] [pid]` | чого чекає кожен потік, як довго і хто може його розбудити; `-s` додає стек ядра |
| `diag leaks [секунди]` | чого побільшало за цей час і хто це тримає: об'єкти, пам'ять, handle, файли, потоки |
| `diag time [pid]` | куди йде час процесу чи його потоків: робота, черга до процесора, очікування за видами |
| `diag latency` | скільки тривають пробудження, переривання й запити до дисків, найгірший випадок і його причина |
| `diag drivers [пристрій]` | що кажуть драйвери про свої пристрої: порти, черги, регістри |
| `diag disks`, `cpus`, `timer`, `random` | диски й кеш секторів, процесори й переривання, годинники, генератор випадкових чисел |

Хто тримає певний об'єкт, показує `handles -k <koid>`.

## Чужий код

У репозиторії його немає: `make` завантажує musl, compiler-rt, libc++, Mbed TLS, zlib, libpng, FreeType, minimp3, curl, Git, libarchive та бібліотеки стиснення. Версії, адреси й контрольні суми — у `third_party/sources.cfg`; щоб оновити бібліотеку, досить змінити її рядок. Код і зібране лежать у `external/`.

**Порт** — програма чи бібліотека з власною системою збирання. Потрібні рядок у `sources.cfg`, назва в `THIRD_PARTY_NAMES` (`lib/build.mk`) і два файли:

```make
# lib/xz/build.mk: назва, файли на диску, що має бути зібрано раніше
$(eval $(call port,xz,system/libs/liblzma.so.5))
```

```sh
# lib/xz/port.sh
licenses="COPYING COPYING.0BSD"
port_build() { cmake_port shared "$src" -DXZ_TOOL_XZ=OFF; }
```

Порт збирається знову, лише коли змінилися його версія, рецепт або бібліотеки під ним. Журнали — у `build/ports/<назва>/`. `make browser-deps` додає бібліотеки для майбутнього браузера: SQLite, Brotli, libjpeg-turbo, libwebp та інші.

### FFmpeg

```bash
make ffmpeg                    # поширені формати, близько 13 МБ на диску
make ffmpeg FFMPEG_SET=full    # усе, що є у FFmpeg, близько 30 МБ
```

Після цього кожен образ містить бібліотеки FFmpeg, команди `ffmpeg` і `ffprobe` та Video Player. Типовий набір лише декодує: H.264, H.265, VP8, VP9, MPEG, Theora; AAC, MP3, Opus, Vorbis, FLAC, AC-3, DTS; субтитри SRT, ASS, WebVTT, DVD, Blu-ray. Повний список — у `tools/ffmpeg.sh`.

## Драйвери в просторі користувача

Драйвер — звичайний процес без привілеїв: тека `/system/drivers/<назва>/` зі статичною програмою й маніфестом `<назва>.drv`:

```
class = edu             # якою мовою драйвер говорить з клієнтами
match = pci 1234:11e8   # вендор:пристрій, або pci-class 01:08:*
open = any              # хто може користуватися: system (типово) або any
```

Служба `devmgr` під час старту запускає по процесу на кожен пристрій, якого не взяло ядро, дає йому handle лише цього пристрою і перезапускає після збою. Драйвер пишеться з `driver.h`, клієнт — з `driver_client.h`; дані йдуть кільцями у спільній пам'яті, без копіювання. Зразок на двісті рядків — `system/drivers/edu/` (QEMU `-device edu`). Стан показує `lsdev`, швидкість — `devtest bench`.

Без IOMMU пристрій може писати в будь-яку пам'ять, тож драйверу з DMA доводиться довіряти так само, як ядру.

## Будова

| Тека | Що в ній |
|---|---|
| `kernel/arch/x86_64/` | процесор, переривання, таймери, SMP, системні виклики; `boot/uefi/` — EFI-завантажувач |
| `kernel/mm/`, `kernel/proc/` | пам'ять; процеси, планувальник, об'єкти ядра |
| `kernel/fs/`, `kernel/net/`, `kernel/drivers/` | файлові системи й термінали; мережа; драйвери |
| `kernel/include/shared/` | інтерфейси, спільні для ядра й програм |
| `lib/` | бібліотеки програм і рецепти портів |
| `system/`, `apps/` | системні програми; програми з вікнами |
| `platforms/`, `tools/` | правила образу й QEMU; скрипти збирання |
| `test/` | тести, які запускаються на вашому комп'ютері |

Докладніше про кожну частину — у файлах `CLAUDE.md` в цих теках (англійською) і на початку самих файлів коду.

Ліцензія — Apache 2.0 ([LICENSE](LICENSE)). MyOS частково спирається на роботу FreeType Team (© The FreeType Project, <https://freetype.org>, ліцензія FTL); ліцензії решти бібліотек — у їхньому коді в `external/`.

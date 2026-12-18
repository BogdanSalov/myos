# MyOS
Operating system

Навчальна операційна система для **x86_64**. Завантажується з **UEFI** через завантажувач UBS: диск (GPT з EFI System Partition і окремим системним розділом) у QEMU або флешка на справжньому ПК.

## Що потрібно (Fedora)

```bash
sudo dnf install gcc make nasm binutils util-linux dosfstools mtools \
    qemu-system-x86 edk2-ovmf
```

Debian/Ubuntu: `gcc make nasm mtools dosfstools fdisk qemu-system-x86 ovmf`.

Необов'язково: `musl-gcc` (Fedora `musl-gcc`, Debian/Ubuntu `musl-tools`) — тоді збирається ще тестова програма musl `musltest` (див. «Програми з musl»). Для динамічних програм — зібраний musl (папка з `include/` і `lib/`, типово `/home/bohdan/Завантажене/musl`, див. «Динамічні програми»).

Для EFI-завантажувача встановіть Rust 1.100.1 або новіший і ціль
`rustup target add x86_64-unknown-uefi`. Rust і Cargo використовуються тільки
в `kernel/arch/x86_64/boot/uefi/`. Ядро збирається GCC та NASM.
Запускайте `make` без `sudo`.

## Збирання і запуск

```bash
make -j4                 # ядро, програми та готовий build/myos.img
make build -j4           # лише ядро й програми
make run                 # запуск у QEMU, за замовчуванням TCG і мережа QEMU
make qemu                # те саме, що make run
make run QEMU_DISPLAY=none
make qemu-debug          # журнал переривань у build/qemu-debug.log, GDB на :1234
make usb-init DEV=/dev/sdX  # підготувати флешку, команда стирає її після підтвердження
make usb                  # оновити файли на підготовленій флешці
```

Ядро збирається в `build/kernel/kernel.bin`, програми — в `build/bin/`,
а EFI-завантажувач — у `build/uefi/`.

За першої збірки Make створює конфігурацію x86-64 у `build/config/`.
Для власних параметрів запустіть, наприклад:

```bash
sh tools/configure.sh --arch x86_64 --cflags '-g3' --image-size 128 --without-musl
make -j4
```

Скрипт також приймає `--cross-compile PREFIX` і `--ldflags FLAGS`.
Нові платформи додаються в `platforms/<назва>/` із власними файлами
`toolchain.sh`, `kernel.mk` та `image.mk`. Наразі реалізовано x86-64 UEFI.
Правила компіляції лежать у `kernel/build.mk`, `apps/*/build.mk` і
`lib/*/build.mk`, а правила формування образу й запуску — у профілі платформи.

Збирання йде з `-Werror`: будь-яке попередження компілятора — помилка.

Сценарії в `test/`, які очікують конфігурацію GRUB, призначені для старого образу.

**Командний рядок ядра.** Передайте `BOOT_ARGS="…"` до `make image`, `make run` або `make usb`. Завантажувач читає `/EFI/MyOS/BOOT.CFG` і передає до 255 друкованих ASCII-байтів у записі UBS.
`root=<диск>` — коренева файлова система (`root=sda`, `root=nvme0`, `root=usb0`, `root=tmpfs` — без диска;
`root=UUID=XXXX-XXXX` — диск, чия FAT має такий серійний номер, як показує `blkid`: так `make usb` вказує флешку);
`nousb` — без драйвера USB (xHCI); `usbhid=boot` — USB-миші в boot protocol замість розбору дескриптора звітів (якщо якась миша поводиться дивно);
`loglevel=N` (0–7) — які повідомлення ядра видно на екрані (за замовчуванням 4: помилки й попередження),
`debug` — усі, `quiet` — лише помилки. Повний журнал завжди йде на COM1 і в `dmesg`;
`noapic` — контролер переривань 8259 замість APIC (диски тоді опитуються);
`crashtest=stack` — перевірка сторінок-охоронців (переповнення стеку ядра, паніка);
`clocksource=tsc|hpet|pmtimer|pit` — джерело часу; `timer=deadline|oneshot|periodic|pit` — таймер подій
(за замовчуванням таймер локального APIC без постійних тиків); `nowatchdog` — без NMI watchdog,
`crashtest=lockup` — його перевірка; `crashtest=spinlock` — перевірка замків (той самий спін-замок двічі → паніка);
`init=<програма>` — інший перший процес (`init=/mnt/sda/apps/myinit`, `init=sh` — оболонка замість init);
`nosmp` — лише перший процесор, `maxcpus=N` — не більше N процесорів, `noirqbalance` — переривання пристроїв лише на першому процесорі; `crashtest=tsc` і `crashtest=tscfail` —
перевірка синхронізації TSC (процесор 1 поводиться так, ніби його TSC відстає на секунду).
`ip=a.b.c.d[/довжина]` і `gw=a.b.c.d` — адреса першої мережевої картки й шлюз (`ip=off` — не налаштовувати, `ip=dhcp` — адресу дасть `dhcpc`, `ip=qemu` — `10.0.2.15/24` і шлюз `10.0.2.2`, як у мережі QEMU, `gw=none` — без маршруту за замовчуванням). Без `ip=` на справжньому комп'ютері адресу бере `dhcpc` від роутера (DHCP), а у віртуальній машині (біт hypervisor у CPUID) — `ip=qemu`.
Слова, яких ядро не знає (`single`, `autotest`), і все після `--` ядро передає init як аргументи, невідомі `назва=значення` — як змінні середовища.
Стан: `cat /proc/timer` (джерело часу, таймер, процесори: який процес виконується, лічильник витіснення, замки,
ядро й потік у ядрі, синхронність TSC), `cat /proc/cpuinfo` (запис на кожен запущений процесор), `Cpu:` у `/proc/<pid>/status` (на якому ядрі працює процес),
`cat /proc/interrupts` (лічильники по ядрах і куди йде кожне переривання), `cat /proc/sched` (черга кожного ядра: що виконується, скільки чекає, скільки потоків забрало чи віддало).
Програма може прив'язати потік до ядер через `sched_setaffinity` (`<sched.h>`, як у Linux).
Програми можуть мати кілька потоків: `clone` з прапорцями Linux і базовий pthread у бібліотеці (`<pthread.h>`: потоки, м'ютекси, умовні змінні, `once`, ключі, бар'єри, rwlock); потоки однієї програми виконуються на різних ядрах одночасно.

**Роздільна здатність.** Завантажувач передає поточний 32-бітний framebuffer GOP через UBS, коли він відповідає умовам профілю QEMU/OVMF. Доступність framebuffer після виходу з UEFI Boot Services на реальних ПК потребує перевірки.

**Мережа.** Стек за шарами, як у Linux: пристрої (`lo` і `eth0` — Intel e1000 або Realtek RTL8111/8168, типова картка ноутбуків і материнських плат; QEMU додає `e1000` сам, `-device e1000e` має MSI), Ethernet, ARP з таблицею сусідів, IPv4 з таблицею маршрутів, ICMP, UDP і сокети `AF_INET`: UDP і ping-сокети (`socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP)`), `AF_UNIX` поряд. TCP поки немає. Програми: `ping`, `ifconfig`, `route`, `nc -u`, `dhcpc` (адреса від DHCP-сервера; init запускає його з `ip=dhcp` і на справжньому комп'ютері без `ip=`), `host` (DNS; сервери — `/config/net/dns.cfg`, оренда DHCP — `/config/net/dhcp.cfg`). Стан: `/proc/net/dev`, `nic`, `arp`, `route`, `udp`, `snmp`. Адреса картки — з командного рядка ядра (`ip=`, `gw=`) або `ifconfig`.

Зв'язок з Linux через tap (`make tap-nat` після кожного перезавантаження Linux: створює `tap0` з адресою хоста `192.168.56.1/24`, якщо його нема, через `sudo`; це ті самі параметри, що й у `make run QEMU_NET=tap`):

```bash
make tap-nat
make run QEMU_NET=tap                  # гість 192.168.56.2/24, шлюз 192.168.56.1, картка e1000e
                                # (змінити: make run QEMU_NET=tap TAP=tap1 NET_IP=10.1.0.2/24 NET_GW=10.1.0.1 NET_DEV=e1000)
ping 192.168.56.2               # з Linux
nc -u 192.168.56.2 6000         # з Linux, у гості перед цим: nc -u -l 6000
```

Інтернет і DHCP для гостя: той самий `make tap-nat` вмикає NAT через хост, а якщо встановлено dnsmasq — ще й DHCP і DNS на tap0; тоді `make run QEMU_NET=tap NET_IP=dhcp`. З іншими `TAP`, `NET_IP`, `NET_GW` передайте їх і `make tap-nat` (адреса хоста — `NET_GW` з довжиною префікса з `NET_IP`). У гості: `ping 1.1.1.1`, `host example.com`. Без tap те саме дає звичайна мережа QEMU (`-netdev user`, адреса за замовчуванням 10.0.2.15 збігається з нею): так працюють `make run` і `make qemu-debug` за замовчуванням.

У гості:

```
ping 192.168.56.1               ping -c 3 -s 1400 192.168.56.1, Ctrl-C — статистика
ifconfig                        усі інтерфейси; ifconfig eth0 192.168.56.3/24 up, ifconfig eth0 down
route                           таблиця; route add default gw 192.168.56.1, route add -net 10.9.0.0/16 gw ...
nc -u 192.168.56.1 5555         рядки з клавіатури — датаграми до Linux (там: nc -u -l 5555)
nc -u -l 6000                   друкує датаграми, що прийшли на порт 6000, і відповідає першому відправнику
cat /proc/net/arp               сусіди та їхній стан (REACHABLE, STALE, ...)
```

`make run QEMU_NET=tap` і `make qemu-debug` запускають QEMU з `-serial stdio`: журнал ядра йде в термінал Linux (порт COM1, `/dev/ttyS0`), що зручно для налагодження.

**Консолі.** Після завантаження `init` (за `/config/init.cfg`) запускає дві програми: `seatd` (роздає екран і пристрої вводу) і `consoled` (текстові консолі). Alt+F1…F6 — шість консолей з окремою оболонкою в кожній (оболонка стартує, коли консоль показали вперше, і перезапускається, якщо завершилась), Ctrl+Alt+F1…F12 — будь-який віртуальний термінал (композитор займає F7). Shift+PageUp/PageDown або колесо миші — прокрутка назад (1000 рядків на консоль). Текст іде в UTF-8, але шрифт поки лише ASCII: інші символи показуються як `?`. До старту `consoled`, а також у разі `panic`, ядро саме показує журнал на екрані (рання консоль). Без `/dev/fb` (текстовий режим VGA) або коли `consoled` не запускається, оболонка працює на послідовному порту `/dev/ttyS0`.

Після запуску в оболонці (`help` — вбудовані команди і список програм):

```
ls                              ls -l — з розмірами й датами; / — кореневий диск, там же /proc, /dev, /tmp, /mnt
cd /mnt/fda                     інші диски змонтовані в /mnt/<диск>
cd Documents
cat "Read me first.txt"         (або read) імена з пробілами — в лапках
cd ..
mkdir notes
write notes/a.txt Перший рядок  створює файл і замінює вміст
append notes/a.txt Ще рядок     дописує в кінець
touch notes/b.txt               порожній файл
rm notes/a.txt                  (або delete) — файл чи порожній каталог
editor notes/b.txt              редактор на весь екран (стрілки, Ctrl+S зберегти, Ctrl+Q вийти)
proc, proc -l                   процеси: стан, час процесора, пам'ять
handles, handles 12             handle усіх процесів (чи процесу 12): тип, koid, права, сигнали, з ким
                                спільний об'єкт (peer: — інший кінець каналу), подробиці; -t channel — один тип,
                                -k 1030 — хто тримає об'єкт; handles -o — усі живі об'єкти ядра (і ті, що
                                лише в повідомленнях каналів), handles -s — скільки об'єктів кожного типу
meminfo                         пам'ять: фізична, ядро, програми, карта пам'яті
cpuinfo, cpuinfo -a             (або cpuid) процесор, кеші, частота, можливості
date, uptime                    дата й час (годинник CMOS), час роботи і завантаження CPU
cat /proc/meminfo               інформація про систему як файли: ls /proc, cat /proc/self/status
cat /proc/self/handles          handle процесу (права літерами rwmdtWsk: read write map duplicate transfer
                                wait signal kill); cat /proc/kobjects — об'єкти ядра за типами й поодинці
echo привіт > /tmp/a.txt        перенаправлення: > (замінити), >> (дописати), < (ввід), 2> (помилки), 2>&1
proc | grep sh                  конвеєр: вивід однієї програми йде на вхід іншої
ls /apps | wc                   рядки, слова, байти; head -n 3, grep -i -v -c
cat                             без файлів читає клавіатуру до Ctrl+D (або вхід конвеєра)
lspci, lspci -v, lspci -t       пристрої PCI/PCIe: список, подробиці (BAR, MSI, лінк PCIe), дерево шин
lspci -k                        який драйвер ядра взяв пристрій
lspci -xxx -s 00:01.1           простір конфігурації пристрою в шістнадцятковому вигляді
acpi, acpi -v, acpi -t APIC     ACPI: процесори, APIC, ECAM, вимкнення; таблиці докладно
acpi -x FACP, acpi -d /tmp      таблиця в шістнадцятковому вигляді; копії всіх таблиць у файли
hexdump [-s N] [-n N] файл      будь-який файл чи пристрій байтами (hexdump /dev/acpi/RSDP)
cat /proc/disks                 диски: драйвер, розмір, сектор, файлова система, модель, контролери, кеш секторів
cat /proc/usb                   USB: контролери xHCI, стан кожного порту (USB2/USB3, підключено, швидкість), пристрої й драйвери
mount, mount fda /mnt/f         змонтовані ФС; підключити диск (mount -t tmpfs x /mnt/ram — диск у пам'яті)
umount /mnt/f                   відключити (не вийде, поки там відкриті файли чи чийсь поточний каталог)
dmesg, dmesg -l 4               журнал ядра (усі повідомлення або лише помилки й попередження)
hexdump -n 512 /dev/sda         сирі сектори диска (/dev/<диск>, лише читання)
systest                         перевірка системних викликів
systest loop &                  запуск у фоні; kill <pid> — зупинити
time systest busy 300           скільки працювала програма: real, user, sys
sleep 0.5                       пауза (дроби секунди, 2m, 1h)
Ctrl+C                          зупинити програму (або весь конвеєр) на передньому плані
Стрілки, Home/End, Delete       редагування рядка; вгору/вниз — історія, history — список
evtest mouse, evtest -i         події миші чи клавіатури (власне з'єднання з пристроєм ядра; -i: лише стан)
compositor term                 віконна система на Ctrl+Alt+F7:
                                заголовок тягне вікно (подвійний клік — розгорнути), кутик праворуч унизу
                                змінює розмір, кнопки в заголовку згортають, розгортають і закривають,
                                Alt+F4 закриває, Alt+Tab — наступне вікно (і згорнуте), Ctrl+Alt+F1 — до
                                консолей і назад, Ctrl+Alt+Backspace — вихід; compositor -t 30 — 30 секунд
compositor -s shell|none        оболонка робочого столу (типово shell): панель унизу з кнопкою START,
                                кнопками вікон (клік — показати, ще клік — згорнути, середня кнопка —
                                закрити) і годинником; START — меню програм з /config/applications з
                                пошуком (набирайте текст, Enter запускає), вимкнення й перезавантаження
/config/shell.cfg               wallpaper=/assets/wallpaper.png задає шлях до PNG для Shell
                                wallpaper=none залишає чорний фон. Shell читає файл під час запуску
                                make usb зберігає наявний shell.cfg на флешці
compositor term, term -s 1      термінал у вікні композитора: оболонка sh на псевдотерміналі, кольори й
                                курсор ANSI, Shift+PageUp/PageDown чи колесо — прокрутка назад, вікно
                                можна тягнути й міняти розмір; Ctrl+D чи хрестик закривають;
                                term -g 100x30 — розмір у символах, term програма — інша програма
cat /proc/self/maps             відображення пам'яті процесу (mmap)
halt, reboot, clear
```

**Одне дерево файлів.** На `/` змонтована коренева файлова система, усе інше — всередині неї: `/proc`, `/dev`, `/tmp`, інші диски в `/mnt/<диск>` (`/mnt/fda`, `/mnt/nvme0`). Кореневий диск: `root=` з командного рядка ядра, інакше перший жорсткий диск з оболонкою `/apps/sh`, потім будь-який диск з оболонкою, потім перший диск з FAT; без дисків коренем стає tmpfs. Точці монтування не потрібен каталог на диску: каталоги на шляху до неї (`/mnt`) існують самі, а `ls` каталогу показує його файли разом з точками монтування в ньому.

Оболонка — звичайна програма `/apps/sh` (`apps/sh/sh.c`), її запускає `consoled` у кожній консолі. Вбудованої консолі в ядрі більше немає: запасний варіант — `sh` на `/dev/ttyS0`.

**init.** Системні програми (`init`, `seatd`, `consoled`) лежать у `/apps/core`, решта — в `/apps`. Останнє, що робить ядро, — перетворює pid 1 на програму `init` (як Linux). Шукає її ядро лише в теках `apps`: `init=` з командного рядка (назва — спершу в `apps/core`, потім в `apps`), інакше `apps/core/init`, а якщо й він не запуститься — `apps/sh`; якщо нічого — `panic`. Наш init (джерело `apps/init/init.c`) читає `/config/init.cfg` (у джерелах `apps/init/init.cfg`, там і опис формату) а назви програм шукає через `PATH` (від ядра `/apps/core:/apps`; якщо init на іншому диску — спершу теки цього диска), як і оболонка:

У `/config/init.cfg` параметр `boot_profile = graphical` запускає робочий стіл на VT 7. Щоб завантажуватися в текстову консоль, зміни його на `boot_profile = console`. У графічному профілі текстові консолі залишаються доступними через Ctrl+Alt+F1…F6. За відсутності framebuffer обидва профілі запускають `sh` на `ttyS0`.

Щоб вибрати профіль лише на одне завантаження, додай окреме слово `console` або `graphical` до параметрів ядра. Режими `single` та `autotest` також можуть перевизначити профіль. Команда `init -n console` покаже список відповідних служб без запуску.

Дії: `sysinit`, `wait`, `once`, `respawn` (програму, що завершилась невдовзі після старту, запускає знову із затримкою 250 мс, далі 500 мс і так удвічі довше до 8 с; програму, що завершилась тричі за 5 секунд, більше не запускає), `fallback` (лише коли якийсь `respawn` здався), `shutdown`, `poweroff`, `reboot`. Умови задають профіль або режим завантаження, а також наявність файлів (`/dev/fb`, `!/dev/fb`). Конфігурації без `boot_profile` використовують режим `default`. `init -n` показує, що запустилося б, `init -n -f файл режим` — перевірка іншого конфігу. `halt` і `reboot` в оболонці просять init (`SIGUSR2`, `SIGTERM`): він виконує рядки `shutdown`, завершує програми і лише тоді вимикає машину. Сигнали, яких init не перехоплює (і `SIGKILL`), його не зупиняють; якщо init завершиться, ядро зупиняється з `panic`.

init побудований на об'єктах ядра (`libsys`). Рядки без терміналу він запускає через `mx_process_spawn` (без `fork`), кожну програму у власній групі процесів, і стежить за ними через handle процесів. Усе, на що init чекає, лежить в одному наборі очікування (`mx_waitset_*`): кінці процесів (`MX_SIGNAL_TERMINATED`), таймери перезапуску, канали реєстру служб і подія, яку ставлять обробники сигналів (`SIGCHLD`, `SIGTERM`, `SIGUSR1/2`). Рядки з терміналом (`ttyS0`, `console`) і далі запускаються через `fork`, бо дитина має спершу створити власну сесію. Їх, як і сиріт, init прибирає через `waitpid`.

**Реєстр служб.** Кожна програма, яку init запустив через `spawn`, отримує стартовий handle 0: канал до init. Через нього вона може зареєструвати назву, під'єднатися до вже зареєстрованої назви або отримати ще один канал до реєстру, щоб передати його своїй дитині. Клієнтська частина входить у `libsys` (`<libsys/svc.h>`):

```c
mx_handle_t root, svc, client, conn;
mx_svc_root(&root);                        // стартовий handle 0 від init
mx_svc_register(root, "echo", &svc);       // служба: сюди приходять клієнти
mx_svc_connect(root, "echo", &client);     // клієнт: канал до служби
mx_svc_accept(svc, MX_SEC(1), &conn);      // служба: інший кінець цього каналу
```

Назва лишається зареєстрованою, доки служба тримає свій кінець каналу. Коли служба його закриває чи завершується, назва знову вільна, а `mx_svc_connect` повертає `MX_ERR_NOT_FOUND`.

Канал до реєстру передається далі по ланцюжку запусків. `consoled` запускає оболонку кожної консолі через `mx_spawn` з `MX_SPAWN_NEW_SESSION` (нова сесія, pty — її керівний термінал) і дає їй власну копію каналу (`mx_svc_clone`). Оболонка так само дає кожній програмі, яку запускає, свою копію (`spawn_handles`). Тому, наприклад, `compositor`, набраний у консолі, знаходить `seatd`. Програми, запущені через `fork` (оболонка у вікні `term`, оболонка на `ttyS0`), каналу до реєстру не мають.

**seatd** — служба `seat` у реєстрі. Вона вирішує, хто зараз володіє екраном і вводом, і більше нічого не робить: не малює, не складає вікна, не перекладає клавіші в символи. `consoled` (VT 1–6) і композитор (VT 7) під'єднуються до неї через реєстр. Framebuffer сеанс отримує як handle дескриптора з правами `READ | WRITE`, `DUPLICATE`, `TRANSFER`, `WAIT` і робить з нього дескриптор (`mx_handle_to_fd`); `seatd` тримає власний дескриптор того самого відкриття, щоб переносити master.

**Ввід — це канали.** Файлів `/dev/input/*` більше нема. Пристрій вводу ядра (клавіатура PS/2; «миша» — усі вказівні пристрої разом, PS/2 і USB) — це канал: `mx_input_connect(MX_INPUT_KEYBOARD, 0, &h)` дає нове з'єднання, в яке ядро пише повідомлення `input_msg_t` (`input.h`): `INPUT_MSG_EVENTS` — до 64 подій `input_event_t` цілими групами (рух миші, клавіша, кожна закінчується `SYN_REPORT`), `INPUT_MSG_INFO` — що це за пристрій і його стан (перше повідомлення з'єднання; положення вказівника, кнопки, модифікатори). Запис у своє з'єднання: `INPUT_MSG_GET_INFO` — надіслати `INFO` ще раз, `INPUT_MSG_EVENTS` — підкинути події, ніби їх дав пристрій (усім з'єднанням; для тестів). Під'єднується до пристроїв лише `seatd`: сеанс, який зараз показано, отримує від нього по новому каналу на кожен пристрій (кінець без `WRITE`: сеанс не може підкидати події) і `seatd` пересилає туди кожне повідомлення пристрою. Під час перемикання VT `seatd` просто закриває свої кінці: те, що вже в черзі, сеанс ще прочитає, а потім побачить `MX_SIGNAL_PEER_CLOSED`. Нічого в ядрі відкликати не треба, і драйвер у програмі (пізніше) зможе так само віддати `seatd` свій канал. Ctrl+Alt+F1…F12 `seatd` бачить раніше за сеанс і залишає собі. Сеанс чекає на канали в `mx_waitset` (`MX_SIGNAL_READABLE`) і читає їх через `input_read`. Програма без каналу до реєстру (запущена через `fork`) або там, де `seatd` не працює, під'єднується до пристроїв сама (`lib/libseat/seat.c`). `evtest` — інструмент налагодження: має власне з'єднання поряд із `seatd` і бачить усі події, хоч який сеанс показано.

Команди — це програми з каталогів `apps`. Оболонка шукає команду так:
1. `apps/<назва>`: спершу на диску поточного каталогу (`/mnt/<диск>/apps`), потім `/apps` кореневого диска, потім `/mnt/<диск>/apps` жорстких дисків і решти;
2. вбудовані команди: `cd`, `pwd`, `start`, `jobs`, `history`, `help`, `clear`, `exit`, `halt`, `reboot`;
3. програма в поточному каталозі або за шляхом (`dir/prog`, `/mnt/fda/x/prog`).

Слово `start` не потрібне, але працює. `&` у кінці запускає програму у фоні, `jobs` показує фонові програми. Ctrl+C зупиняє програму на передньому плані, а в рядку вводу — скасовує рядок.

Конвеєри й перенаправлення: `a | b | c`, `> файл`, `>> файл`, `< файл`, `2> файл`, `2>&1`, `&` у кінці. Програми конвеєра — одна група процесів: Ctrl+C зупиняє їх усі. Кожна програма стартує з дескрипторами 0, 1, 2 (stdin, stdout, stderr) оболонки (термінал консолі), якщо оболонка не перенаправила їх. Редагування рядка: стрілки вліво/вправо, Home/End (Ctrl+A/Ctrl+E), Backspace, Delete, вгору/вниз — історія (32 команди), Ctrl+U — очистити рядок, Ctrl+L — очистити екран.

Диски: дискета (`fda`), IDE (`hda`–`hdd`), SATA через AHCI (`sda`, `sdb`...), NVMe (`nvme0`, `nvme1`...), USB-флешки й кардрідери (`usb0`, `usb1`...); список — `cat /proc/disks`.
Флешки (USB 3 і USB 2 на контролері xHCI, без хабів): вставлена до старту монтується, як інші диски, у `/mnt/usb0`; вставлена пізніше — одразу в `/mnt/usbN`; витягнута — відмонтовується, якщо на ній нічого не відкрито (інакше лишається, а читання й запис дають помилку). Вставлена знову — те саме ім'я. Стан портів і пристроїв — `cat /proc/usb`. Миші USB (дротові й приймачі бездротових, на кореневих портах) працюють разом з PS/2: усі дають події одного пристрою «миша» (кнопки 1–5, колесо, горизонтальне колесо), їх можна вставляти й витягувати будь-коли; `evtest mouse` показує події. Планшет QEMU (`usb-tablet`, абсолютні координати) теж рухає вказівник.
Файлові системи: FAT12, FAT16, FAT32 (диск без таблиці розділів, розділ MBR або GPT — «Basic data» чи EFI System),
підкаталоги, довгі імена (VFAT), запис на всі диски; procfs на `/proc`
(`version`, `uptime`, `meminfo`, `cpuinfo`, `video`, `memmap`, `mounts`, `<pid>/status`, `<pid>/cwd`, `<pid>/fd`, `self`);
devfs на `/dev` (`null`, `zero`, `console` — системна консоль: послідовний порт або консоль, куди її перенаправили, `ttyS0` — COM1, `tty` — керуючий термінал процесу, диски `sda`, `nvme0`... — сирі сектори, `pci/<шина:пристрій.функція>` — простір конфігурації, `acpi/<таблиця>` — таблиці як є); `/proc/pci` (`devices`, `<пристрій>`) і `/proc/acpi` (`info`, `tables`, `<таблиця>`) — те саме текстом; термінали `/dev/ptmx` і `/dev/pts/N` (pty); tmpfs на `/tmp` (файли в пам'яті, до половини RAM, зникають після перезавантаження) і на `/dev/shm` (спільна пам'ять: `shm_open`, `memfd_create`).
Усе проходить через VFS (`kernel/fs/vfs.c`): монтування, vnode, відкриті файли; опис у `kernel/include/fs/vfs.h` і `FIXES.md`.

### Каталог робочого столу

Shell показує вміст каталогу `/Desktop`. Щоб використати інший каталог, задай абсолютний шлях у `/config/shell.cfg`, наприклад `desktop_dir=/Documents`, і перезапусти Shell. Список оновлюється автоматично. Колесо миші перемикає сторінки, якщо значки не вміщаються на екрані. Подвійний клік відкриває теку у Files або передає файл програмі, зареєстрованій для його розширення.

Праворуч на панелі завдань Shell працюють вбудовані аплети годинника й мережі. Натисни на мережевий аплет, щоб побачити стан з’єднання, назву інтерфейсу та його IPv4-адресу. На вузькій панелі годинник має пріоритет. Вбудовані аплети реєструються в `apps/shell/panel_applets.c`.

Щоб створити ярлик програми, збережи файл `Термінал.desktop` у цьому каталозі.

```ini
[Desktop Entry]
Type=Application
Exec=/apps/term
```

Назва ярлика на екрані береться з назви файлу. `Exec` приймає абсолютний шлях і аргументи в подвійних лапках. `Terminal=true` запускає команду в терміналі. Для ярлика на локальний файл чи теку використовуй `Type=Link` і `URL=/Documents` або `URL=file:///Documents`.

## Робота з образом диска в Linux

Образ і USB використовують дві GPT-партиції. Перша має мітку `MYOSEFI`.
Вона займає 64 МіБ і містить `BOOTX64.EFI`, ядро та `BOOT.CFG`.
Друга має мітку `MYOSROOT` і містить `/apps`, `/config`, `/assets`
та `/system`, якщо зібрано динамічні бібліотеки. У стандартному образі
обидва розділи відформатовано у FAT32; розмір стандартного образу — 128 МіБ.

```bash
sfdisk --dump build/myos.img
mdir -i build/myos.img@@1M ::/EFI/MyOS  # EFI System Partition
mdir -i build/myos.img@@65M ::          # коренева файлова система MyOS
```

Для монтування у Linux зупиніть QEMU, під'єднайте образ за допомогою
`sudo losetup --find --show --partscan build/myos.img` і монтуйте потрібний
розділ створеного loop-пристрою. Скрипт створення образу лежить у
`tools/make-disk.sh`.

## Флешка

Флешка має ту саму розмітку. EFI-завантажувач читає ядро з ESP і передає через UBS UUID кореневого розділу.

```bash
make usb-init                  # один раз; бере єдину вставлену USB-флешку
make usb-init DEV=/dev/sdb     # якщо флешок кілька
make usb                       # після кожної зміни: копіює ядро, EFI-завантажувач, програми і config, відмонтовує
```

- `make usb-init` показує флешку (модель, розмір, розділи) і стирає її лише після введеного `yes`. Береться тільки USB- або знімний диск; диск, змонтований на `/` чи `/boot`, не береться ніколи. Ventoy чи іншу розмітку видаляти вручну не треба, але все на флешці (зокрема ISO з Ventoy) зникне.
- `make usb` знаходить флешку за збереженим UUID `MYOSROOT` у `.usb-drive`. Без цього файлу вона знаходить єдиний підготовлений кореневий розділ на USB. Для переходу зі старої схеми з одним розділом спочатку зробіть резервну копію, а потім виконайте `make usb-init`.
- Команди для диска йдуть через `sudo` (пароль спитає сам). Для `make usb` флешка монтується через `udisksctl` (без пароля на робочому столі), інакше через `sudo mount`, і після копіювання відмонтовується. Якщо ви змонтували її самі (у файловому менеджері чи в каталог), вона так і лишається змонтованою: перед тим як витягати, відмонтуйте її.
- Ядро саме читає флешку (драйвер xHCI і USB mass storage): EFI-завантажувач передає через UBS `root=UUID=<UUID розділу MYOSROOT>`, і цей розділ стає кореневою файловою системою, хоч би яке ім'я `usbN` вона отримала (інший диск з `/apps/sh` у тому самому ПК не заважає). Зміни в `/` лишаються на флешці. Диски SATA/NVMe цього ПК, як завжди, у `/mnt/<диск>`.

### Якщо ПК перезавантажується чи зависає

Передайте параметри діагностики під час оновлення флешки, наприклад
`make usb BOOT_ARGS="bootdebug nosmp"`. Для завантаження потрібен режим UEFI.
Поточний EFI-файл не підписано для Secure Boot.


Перевірка без флешки: `make usb-init DEV=/dev/loopN USB_ANY_DISK=1` на образі, підключеному через `losetup -fP --show файл.img`.

## Програми

Програми пишуться на C з бібліотеками в `lib/`. Кожна бібліотека має власний каталог з кодом і заголовками. Спільні з ядром заголовки лежать у `kernel/include/shared/`.

- `stdio.h`: `printf`, `putchar`, `puts`, `getchar`, `scanf`, `perror`, `stdin`/`stdout`/`stderr`, `fopen` (режими `"r"`, `"w"`, `"a"`, `"+"`, `"x"`, `"e"`)/`fdopen`/`fclose`, `fread`/`fwrite`, `fgets`/`fputs`, `fprintf`, `fseek`/`ftell`/`fsize`, `feof`/`ferror`, `remove`, `rename`/`renameat`/`renameat2`. Шляхи відносні до поточного каталогу програми або абсолютні (`/mnt/fda/dir/file`).
- Файли як у POSIX/Linux: `fcntl.h` — `open(path, O_RDWR | O_CREAT, 0644)`, `openat`, `creat` (`O_RDONLY`/`O_WRONLY`/`O_RDWR`, `O_CREAT`, `O_EXCL`, `O_TRUNC`, `O_APPEND`, `O_NONBLOCK`, `O_CLOEXEC`, `O_DIRECTORY`, `O_NOCTTY`; `AT_FDCWD`); `sys/stat.h` — `stat`/`fstat`/`lstat`/`fstatat` заповнюють `struct stat` Linux (`S_ISREG`, `S_ISDIR`, `S_ISCHR`..., `st_size`, `st_ino`, `st_dev`, `st_mtime`), `mkdir(path, mode)`, `mkdirat`; `dirent.h` — `opendir`/`readdir`/`closedir`/`rewinddir`/`seekdir`/`telldir`/`dirfd`/`fdopendir` поверх `getdents64` (кожен каталог починається з `.` і `..`, `d_type` дає тип без `stat`). Користувачів і прав доступу немає: `st_mode` має фіксовані біти (FAT `rwxr-xr-x`, tmpfs `rw-r--r--`, `/proc` лише читання), символічних посилань немає (`lstat` = `stat`).
- `unistd.h`: `close`/`read`/`write`/`lseek` (можна за кінець файла: проміжок читається нулями), `dup`, `dup2`, `pipe`, `isatty`, `chdir`/`fchdir`, `getcwd`, `unlink`/`unlinkat`/`rmdir`, `access`/`faccessat`, `truncate`, `fsync`, `msleep`/`sleep`, `ticks`, `gettime`, `getpid`, `exit`, `sbrk`.
- `errno.h`: при помилці функції повертають -1 (або NULL) і ставлять `errno` (`ENOENT`, `EACCES`, `EROFS`, `EPIPE`...); `strerror(errno)` і `perror` дають текст.
- `stdlib.h`: `malloc`, `calloc`, `realloc`, `free` (купа росте сама, до 256 МБ); `strtod`, `atof`, `strtol`, `abs`; змінні середовища `getenv`, `setenv`, `unsetenv`, `environ` (дочірні програми їх успадковують; `main(argc, argv, envp)`).
- `math.h`: `sqrt`, `sin`, `cos`, `tan`, `atan2`, `exp`, `log`, `pow`, `floor`, `ceil`, `fmod`... — `float` і `double` працюють, ядро зберігає регістри FPU/SSE кожної програми.
- `time.h`: `clock_gettime`/`clock_getres` (`CLOCK_REALTIME`, `CLOCK_MONOTONIC`, `CLOCK_PROCESS_CPUTIME_ID`), `nanosleep`, `usleep`, `gettimeofday`, `time`, `clock`, `setitimer`/`getitimer` (періодичний `SIGALRM`), `getrusage` (свій час і час дітей), `sched_yield`. Точність — до наносекунд (TSC/HPET), сон коротший за мілісекунду працює.
- `signal.h`: `signal(sig, обробник)` (або `SIG_IGN`, `SIG_DFL`), `kill(pid, sig)`, `raise`, `sigprocmask`, `alarm`, `strsignal`. Ctrl+C — це `SIGINT`; помилка програми — `SIGSEGV`, `SIGFPE`, `SIGILL`; запис у канал без читача — `SIGPIPE`.

- `sys/mman.h`: `mmap`, `munmap`, `mprotect`, `msync` — анонімна пам'ять (`MAP_PRIVATE | MAP_ANONYMOUS`, сторінки з'являються під час першого доступу), спільна з нащадками після `fork` (`MAP_SHARED | MAP_ANONYMOUS`), файли (`MAP_PRIVATE` — копія, `MAP_SHARED` — зміни записуються у файл на `msync`, `munmap` і виході) і пристрої (`/dev/fb`). `ioctl(fd, запит, arg)` у `unistd.h`.
- `fb.h`: екран для програм. Малювати може лише одне відкриття — master (як у DRM): перше відкриття `open("/dev/fb", O_RDWR)` стає ним, поки master є, інше відкриття для запису дозволене лише процесу, що його тримає (`EBUSY`); `FBIO_SET_MASTER`, `FBIO_DROP_MASTER`, `FBIO_IS_MASTER`. `ioctl(fd, FBIOGET_INFO, &info)` дає розмір, `pitch` і формат пікселя, `mmap(NULL, info.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)` — сам framebuffer. Екран через `seatd` отримують лише `consoled` (VT 1–6) і композитор (VT 7): `seat.h` (`seat_open`, `seat_dispatch`, `seat_switch`, `seat_handle`, `seat_poll`) через реєстр init дає віртуальний термінал з `/dev/fb` і каналами вводу (`seat.kbd`, `seat.mouse`), а без `seatd` відкриває `/dev/fb` і під'єднується до пристроїв сама. Звичайна програма малює у вікні композитора й просить повний екран через `gui_set_fullscreen` (див. `gui.h`).
- `poll.h`: `poll(fds, n, мс)` чекає, поки будь-який з дескрипторів буде готовий (`POLLIN`, `POLLOUT`, `POLLHUP`, `POLLNVAL`); працює з каналами (pipe), сокетами, терміналом, звичайними файлами (завжди готові). Тайм-аут -1 — без обмеження, 0 — лише перевірити; сигнал перериває з `EINTR`.
- `fcntl.h`: `fcntl(fd, F_SETFL, O_NONBLOCK)` (читання й запис без очікування: `EAGAIN`), `F_GETFL`, `F_SETFD`/`F_GETFD` з `FD_CLOEXEC` (дескриптор закривається під час `exec`), `F_DUPFD`, `F_DUPFD_CLOEXEC`. До 64 дескрипторів на процес.
- `sys/socket.h`: локальні сокети `AF_UNIX`, `SOCK_STREAM` (+ `SOCK_NONBLOCK`, `SOCK_CLOEXEC`): `socket`, `bind`, `listen`, `accept`, `connect`, `socketpair`, `send`/`recv` (`MSG_DONTWAIT`, `MSG_NOSIGNAL`), `shutdown`, `read`/`write`. Передавання відкритих файлів іншому процесу: `sendmsg`/`recvmsg` з `SCM_RIGHTS` або простіше `send_fds(fd, дані, n, fds, k)` / `recv_fds(fd, буфер, n, fds, &k)` (до 8 за раз). Імена (`/tmp/x.sock`) живуть у ядрі, а не на диску.
- `netinet/in.h`, `arpa/inet.h`, `netinet/ip_icmp.h`, `net/if.h`, `net/route.h`: сокети `AF_INET` — UDP (`SOCK_DGRAM`) і ping (`SOCK_DGRAM`, `IPPROTO_ICMP`), `sendto`/`recvfrom`, `getsockname`/`getpeername`, `setsockopt`/`getsockopt` (`SO_BROADCAST`, `SO_RCVTIMEO`, `SO_REUSEADDR`, `IP_TTL`...), `inet_pton`/`inet_ntop`, `htons`/`htonl`, `ioctl` інтерфейсів (`SIOCGIFADDR`, `SIOCSIFFLAGS`...) і маршрутів (`SIOCADDRT`), `if_nametoindex`.
- Спільна пам'ять (`sys/mman.h`): `shm_open("/назва", O_CREAT | O_RDWR, 0600)` (файл у `/dev/shm`), `shm_unlink`, `memfd_create("назва", MFD_CLOEXEC)` (файл без імені: ділиться передаванням дескриптора), `ftruncate(fd, розмір)` (`unistd.h`), потім `mmap(..., MAP_SHARED, fd, 0)` — усі процеси бачать ті самі сторінки одразу, без копіювання.
- `input.h`: події клавіатури й миші (усі миші, PS/2 і USB, — один пристрій, як `/dev/input/mice` у Linux). Пристрій — канал (див. **Ввід — це канали** вище): `input_read(h, &msg)` читає одне повідомлення `input_msg_t` (`INPUT_MSG_EVENTS` з масивом `input_event_t` або `INPUT_MSG_INFO` з `input_info_t`), 0 — нічого нема, -1 — канал закрито; `input_get_info(h)` просить `INFO`, `input_inject(h, події, n)` підкидає події (лише з'єднанню з `mx_input_connect`). `input_event_t`: тип `EV_KEY`/`EV_REL`/`EV_SYN`, код клавіші `KC_*` чи кнопки `BTN_*`, значення, час у нс; коди такі самі, як у Linux evdev. Втрачені події (читач не встигає: у черзі каналу не більше 256 повідомлень) позначає подія `EV_SYN`/`SYN_DROPPED`. Ядро символів не дає: розкладка — у програмі, `keymap.h` (`keymap_update`, `keymap_char` — символ, `keymap_bytes` — байти для термінала).
- `termios.h`: термінали (псевдотермінали і `/dev/ttyS0` мають одну дисципліну лінії) і режими термінала. `openpty(&master, &slave, імʼя, NULL, &winsize)` або `posix_openpt` + `grantpt` + `unlockpt` + `ptsname` (`/dev/ptmx` → `/dev/pts/N`). Програма, що працює на `slave`, бачить звичайний термінал (`isatty` = 1), а `master` тримає той, хто показує текст (емулятор термінала). `tcgetattr`/`tcsetattr` з тими самими прапорцями, що в Linux: `ICANON` (рядок віддається після Enter, працюють Backspace, Ctrl+U, Ctrl+W, Ctrl+D), `ECHO`, `ISIG` (Ctrl+C — `SIGINT`, Ctrl+\\ — `SIGQUIT` для групи на передньому плані), `ICRNL`, `OPOST`/`ONLCR`, `VMIN`/`VTIME`; `cfmakeraw` — сирий режим для редакторів; простіше — `tty_raw(fd, &збережений)` (сирий режим, але NL у виводі лишається CR NL) і `tty_readkey(fd, мс)` (символ або код `KEY_UP`, `KEY_LEFT`...: стрілки й інші послідовності ESC вже розібрані), `tty_size(fd, &cols, &rows)`. `ioctl(fd, TIOCGWINSZ/TIOCSWINSZ, &ws)` — розмір вікна (зміна шле `SIGWINCH`), `tcsetpgrp`/`tcgetpgrp`, `TIOCSCTTY`, `tcdrain`, `tcflush`, `tcflow`, `tcsendbreak`, `TIOCOUTQ`, `TIOCCONS` (перенаправити `/dev/console` на цей термінал). Рядок редагується з урахуванням UTF-8 (Backspace стирає весь символ). Сесії: `setsid`, `setpgid`, `getpgid`, `getsid`. Коли `master` закрито, програма отримує `SIGHUP`.
- `vtscreen.h`: екран термінала VT100/ANSI без малювання — розбір UTF-8 у коди Unicode, кольори, прокрутка назад, альтернативний екран (спільний для `term` і `consoled`).
- `gui.h` (libgui): клієнт композитора. `gui_connect()`, `gui_create("назва", ширина, висота, 0)` дає вікно з полем `pixels` (XRGB8888, спільна пам'ять з композитором), малювати прямо в нього або `gui_fill`/`gui_text`, потім `gui_damage(win, x, y, w, h)`; `gui_event(&ev, мс)` дає події `GUI_KEY` (код, символ `ch`, модифікатори), `GUI_MOTION`, `GUI_BUTTON`, `GUI_WHEEL`, `GUI_FOCUS`, `GUI_ENTER`, `GUI_RESIZE` (тоді `gui_resize`), `GUI_CLOSE`, `GUI_FRAME` (кадр показано — можна малювати наступний), `GUI_STATE` (біти `GUI_STATE_FULLSCREEN`, `GUI_STATE_MAXIMIZED`, `GUI_STATE_MINIMIZED`). `gui_set_fullscreen(win, 1)` просить весь екран: композитор знімає рамку, шле `GUI_STATE`, потім `GUI_RESIZE` з розміром екрана, і такий буфер іде на екран напряму; `gui_set_fullscreen(win, 0)` повертає вікно. Так само `gui_set_maximized` (робоча область — екран без зон панелей) і `gui_minimize`. Меню: `gui_create_popup(батько, x, y, w, h)` — поверхня без рамки над усім, з клавіатурою, поки відкрита; `GUI_POPUP_DONE` (клік деінде) — знищити її. Лише оболонка, яку запустив композитор (`compositor -s`, з'єднання в `GUI_FD`): `gui_create_panel(назва, w, h, краї GUI_EDGE_*, зона)` — панель біля країв екрана, `gui_watch_windows(1)` — події `GUI_WINDOW`/`GUI_WINDOW_GONE` про всі вікна, `gui_manage(id, GUI_MANAGE_ACTIVATE|MINIMIZE|CLOSE)` — будь-яке вікно (своє — будь-хто). Приклад: `apps/shell/shell.c`. `gui_fd()` — сокет для `poll` разом з іншими дескрипторами.
- `sysinfo.h` (через `unistd.h`): `sysinfo` (пам'ять, час роботи, завантаження CPU), `proclist`, `memmap` — бібліотека читає їх з `/proc` (`lib/libproctext/proctext.c`, допоміжні функції в `proctext.h`).
- `mount(джерело, каталог, тип)` і `umount(каталог)`: `mount("sdb", "/mnt/sdb", "fat")`, `mount("tmpfs", "/mnt/ram", "tmpfs")`.
- Процеси й термінал (`unistd.h`): `fork()` (копія програми: пам'ять копіюється лише під час запису, відкриті файли спільні; нащадок отримує 0, батько — pid нащадка), `execve(path, argv, envp)`, `execv`, `execvp`, `execl` (замінити програму процесу іншою: pid, відкриті файли й каталог лишаються; повертає лише помилку), `spawn(path, args, flags)` (запуск програми з дескрипторами 0–2 того, хто запускає; `SPAWN_FOREGROUND` — зробити її групу передньою на терміналі, `SPAWN_BACKGROUND` — у фоні), `spawn_group(..., pgid)` (у групі процесів конвеєра), `spawn_handles(path, args, flags, pgid, handles, n)` (те саме, і handle переходять до нащадка як його стартові, як у `mx_process_spawn`; `waitpid` працює як завжди), `waitpid(pid, &status, WNOHANG)` (код виходу; `WIFSIGNALED(status)` і `WTERMSIG(status)`, якщо програму зупинив сигнал), `stat`, `poweroff`, `reboot`. Старі виклики `getkey`, `setfg`, `termctl`, `clear` прибрано: замість них термінал (`tty_readkey`), `tcsetpgrp`, режими `termios` і `ESC[2J`.

`printf` підтримує ширину, вирівнювання й точність: `%8d`, `%-10s`, `%08lx`, `%.2f`, `%e`, `%g`, `%.*s`.

Оболонка: змінні `export NAME=value` (або `NAME=value`), `unset NAME`, `$NAME`, `$?`; `env` показує їх. Програми шукаються в каталогах `PATH`, потім у `/apps` і `/mnt/*/apps`.

Стек програми росте сам до 8 МБ, розмір виконуваного файлу до 64 МБ. Програми збираються в `build/bin/` (зі спільним `lib/libc/user.ld`) і копіюються в `/apps` образів дисків (`make run QEMU_NET=tap`, `make qemu-debug`) і флешки (`make usb`). Приклади: `apps/coreutils/*.c` (команди), `apps/editor/editor.c`, `apps/systest/systest.c`. Нова команда: файл `apps/coreutils/<назва>.c` і назва в `COREUTILS` у `apps/coreutils/build.mk`.

### Програми з musl

Ядро дає програмі той самий старт, що й Linux (стек `argc`/`argv`/`envp`/`auxv`, номери й аргументи системних викликів x86_64), тож статично зібрана з musl програма працює без змін:

```bash
musl-gcc -static -Wl,-Ttext-segment=0x800000 -O2 prog.c -o prog   # образ з 8 МБ
musl-gcc -static-pie -fPIE -O2 prog.c -o prog                     # або static-pie: ядро саме кладе його з 8 МБ
```

Адреси нижче 8 МБ належать ядру, тому звичайна `-static` програма (типово з 0x400000) потребує `-Ttext-segment`. Динамічні програми — див. нижче. musl не скидає буфер `stdout` перед читанням `stdin`: якщо запрошення без `\n`, перед `scanf` треба `fflush(stdout)` (так само й на Linux). Невідомий системний виклик видно в `dmesg` (`system call N not implemented`). Приклад і перевірки: `apps/musltest/musltest.c` (`make` збирає її, якщо знайде `musl-gcc`; `systest` її запускає).

### libsys: власний API MyOS

`libsys` (каталог `lib/libsys/`) — тонка бібліотека над об'єктами ядра: handle, event, таймер, канал, VMO, процеси й потоки. Вона не залежить від C-бібліотеки (власні заглушки інструкції `syscall`, без `errno`), тож той самий архів `build/libsys/libsys.a` працює і з програмами на вбудованій libc, і з програмами на musl. Підключення: `#include <libsys.h>`.

```bash
# вбудовані програми: заголовок і архів додає Makefile (USER_CFLAGS, правило $(APPS))
# програма з musl:
musl-gcc -static -Wl,-Ttext-segment=0x800000 -I lib/libsys/include prog.c build/libsys/libsys.a -o prog
```

Правила іменування:

| Що | Вигляд | Приклад |
|---|---|---|
| функції | `mx_<об'єкт>_<дія>` | `mx_channel_write`, `mx_process_spawn`, `mx_object_wait_many` |
| типи | `mx_<назва>_t` | `mx_handle_t`, `mx_status_t`, `mx_object_info_t` |
| константи | `MX_<ГРУПА>_<НАЗВА>` | `MX_RIGHT_READ`, `MX_SIGNAL_READABLE`, `MX_OBJ_TYPE_VMO` |
| коди стану | `MX_OK`, `MX_ERR_<НАЗВА>` | `MX_ERR_BAD_HANDLE`, `MX_ERR_TIMED_OUT` |

`mx` — скорочено «MyOS» (як `zx` у Zircon); `sys_*`/`SYS_*` лишаються за обробниками й номерами викликів у ядрі. Об'єкт — це вид об'єкта ядра (`handle`, `object` — будь-який об'єкт, `event`, `timer`, `channel`, `vmo`, `process`, `thread`, `waitset`), дія — дієслово (`create`, `close`, `read`, `wait_one`, `get_info`). Кожен виклик повертає `mx_status_t`, а те, що він створює чи знаходить, віддає через вказівники в кінці списку аргументів. `MX_ERR_*` — це від'ємні номери `errno` Linux, тож `-st` можна віддати в `strerror`; `mx_status_str(st)` дає назву коду. Тайм-аути відносні: `MX_MSEC(100)`, `MX_SEC(1)`, `MX_TIME_INFINITE`.

Крім прямих обгорток над викликами 1001–1046, є помічники: `mx_waitset_*` (набір до 64 handle з `cookie` для циклу подій над `mx_object_wait_many`), `mx_channel_read_wait` і `mx_channel_call` (запит і відповідь, один запит у польоті), `mx_timer_start_once`, `mx_process_wait` (кінець процесу й код виходу; `MX_WAIT_EXITED`, `MX_WAIT_EXIT_CODE`...), `mx_spawn` (запуск у вказаній теці; змінює теку того, хто викликає, на час виклику, тож не для програм з потоками) і `mx_startup_handle(i)`. Опція `MX_SPAWN_NEW_PGROUP` дає дитині власну групу процесів ще до її старту, `MX_SPAWN_NEW_SESSION` — власну сесію, де керівним терміналом стає термінал на дескрипторі 0 (як `setsid` і `TIOCSCTTY`; `ENOTTY`, якщо там не термінал). `mx_object_signal` — один системний виклик без `errno`, його можна викликати з обробника сигналу. `mx_input_connect(MX_INPUT_KEYBOARD | MX_INPUT_MOUSE, 0, &h)` (виклик 1060) — з'єднання з пристроєм вводу ядра (канал, див. **Ввід — це канали**).

Огляд об'єктів (`lib/libsys/src/inspect.c`): `mx_process_list_handles(pid, записи, max, &n)` — усі handle процесу (`pid` 0 — свій) як `mx_handle_record_t` (значення, тип, `koid`, права, сигнали, кількість handle на об'єкт в усій системі, `peer_koid` — інший кінець каналу, рядок подробиць `info`: `queued=2`, `size=4096 pages=1/1`, `pid=12 exit=0`...); `mx_object_list` — кожен живий об'єкт ядра (`koid`, тип, посилання, handle, збережені сигнали), навіть без жодного handle в таблицях (у повідомленнях каналів чи лише в ядрі); `mx_object_get_stats` — живі й створені від старту об'єкти кожного типу; `mx_system_list_processes` — pid і назви процесів; `mx_obj_type_name`/`mx_obj_type_from_name`. Бібліотека читає ці дані з текстових файлів ядра `/proc/<pid>/handles` і `/proc/kobjects` (їх можна дивитися й `cat`), тож нових системних викликів немає, а будь-який процес бачить будь-який інший. Команда `handles` — приклад.

Старі обгортки `h_*` з `kernel/include/shared/handle.h` (`-1` і `errno`) лишаються для сумісності. Константи `libsys` перевіряються під час збирання проти заголовків ядра (`lib/libsys/abi-check.c`), тож розійтися вони не можуть.

### Динамічні програми (musl, `/system/lib`)

Динамічний лінкер — це сам `libc.so` з musl. Ядро лише читає `PT_INTERP` програми, кладе програму з 8 МБ, а лінкер одразу за нею, і передає йому керування (`AT_BASE`, `AT_PHDR`, `AT_ENTRY` в `auxv`). Далі лінкер сам відкриває бібліотеки, відображає їх через `mmap`, робить релокації, TLS, `dlopen`. Шляхи в MyOS:

| Що | Де |
|---|---|
| лінкер (`PT_INTERP` кожної програми) | `/system/lib/ld-myos.so` |
| `libc.so` (той самий файл) | `/system/lib/libc.so` |
| де лінкер шукає бібліотеки | `/system/lib` |
| додаткові каталоги (через `:` або з нового рядка) | `/config/ld.path` |

Потрібна папка з уже зібраним musl, у якій є `include/` і `lib/` (`musl-gcc` не потрібен). `make` шукає її в `MUSL_DIR`: типово `/home/bohdan/Завантажене/musl`, якщо її немає — `~/musl/build`; інша папка: `make MUSL_DIR=/шлях` (без пробілів). З неї `make` складає файл `build/musl/musl-gcc.specs` (`tools/musl-specs.sh`, те саме, що робить `musl-gcc`) і компілює програми musl звичайним `gcc -specs ...`. Якщо musl не знайдено, `make` пише `musl: no musl in MUSL_DIR=...` і просто не збирає цієї частини.

З `lib/libc.so` виходять `build/system/lib/libc.so` і `build/system/lib/ld-myos.so` (той самий файл), а образ для QEMU та `make usb` кладуть цю папку в `/system`. Заголовки лишаються на хості, у MyOS потрібен лише `libc.so`. Ще збираються тестова програма `dyntest` і бібліотеки `libdyntest.so`, `libdynplug.so` (`apps/dyntest/`), їх запускає `systest`.

Щоб лінкер сам шукав бібліотеки в `/system/lib` і `/config/ld.path`, musl треба зібрати з правкою шляхів у `ldso/dynlink.c`. Це робить скрипт (встановлює в ту саму папку, або в другу вказану):

```bash
tar xf musl-1.2.5.tar.gz
tools/musl-build.sh musl-1.2.5            # або: tools/musl-build.sh musl-1.2.5 /інша/папка
```

Скрипт збирає musl з `-fPIE`: лише тоді `libc.a` складається з позиційно-незалежного коду, і з ним можна лінкувати `-static-pie` (gcc у Debian/Ubuntu робить такий код і так, а gcc у Fedora — ні). Якщо `libc.a` у `MUSL_DIR` не такий, `make` пише `musl: ... is not position independent code: musltest-pie skipped` і не збирає `musltest-pie` (решта, зокрема динамічні програми, збирається як завжди).

Якщо `libc.so` зібрано без правки, `make` про це каже, і тестові програми отримують шлях `/system/lib` у себе (`DT_RUNPATH`); свої програми тоді лінкуйте з `-Wl,-rpath,/system/lib`.

Своя програма (`S` — файл специфікацій, який склав `make`):

```bash
S=build/musl/musl-gcc.specs
gcc -specs $S -fPIE -pie -O2 prog.c -o prog                       # PIE: ядро кладе її з 8 МБ
gcc -specs $S -shared -fPIC -O2 lib.c -o libmy.so                 # своя бібліотека → /system/lib
gcc -specs $S -fPIE -pie prog.c -L. -lmy -o prog
```

`PT_INTERP` (`/system/lib/ld-myos.so`) у програму пише сам файл специфікацій. Не-PIE програма (`-no-pie`) потребує `-Wl,-Ttext-segment=0x800000`, як і статична. Лінкер можна запустити й як команду: `/system/lib/ld-myos.so /apps/prog аргументи`. Якщо програма лежить не на кореневому диску (`/mnt/sdb/apps/prog`), а на корені немає `/system/lib/ld-myos.so`, ядро бере лінкер з того ж диска (`/mnt/sdb/system/lib/ld-myos.so`); бібліотеки ж лінкер шукає в `/system/lib` і в каталогах з `/config/ld.path`.

Бібліотека MyOS теж має виклики, яких потребує musl: `readv`/`writev`, `pread`/`pwrite`, `select`, `pipe2`, `dup3`, `uname`, `getuid`..., `getrlimit`/`setrlimit`, `getrandom` (`unistd.h`, `sys/uio.h`, `sys/select.h`, `sys/utsname.h`, `sys/resource.h`). Сигнали — 1–64, `sigaction` з `SA_RESTART` і `SA_ONSTACK` (`sigaltstack`).

## Будова

- `kernel/arch/x86_64/boot/init.asm` — точка входу UBS і перемикання на таблиці сторінок MyOS.
- `kernel/arch/x86_64/boot/ubs.c` — заповнення `boot_info_t` з UBS.
- `kernel/arch/x86_64/` — GDT, IDT, TSS, переривання, APIC, FPU/SSE, SMP, таймери та вхід у системні виклики. Заголовки платформи лежать у `kernel/include/arch/x86_64/`.
- `kernel/kmsg.c` і `kernel/panic.c` — журнал і діагностика ядра. `kernel/drivers/block/` містить реєстр дисків і кеш секторів.
- `kernel/include/shared/` — інтерфейси, спільні для ядра й програм, включно з номерами системних викликів. Спільна реалізація рядкових функцій у `kernel/lib/string.c` збирається окремо для ядра й для програм.
- `kernel/mm/` — фізична пам'ять, 4-рівнева сторінкова адресація, купи, стеки ядра зі сторінками-охоронцями (`kstack.c`), відображення пам'яті `mmap` (`mmap.c`).
- `kernel/proc/` — процеси, планувальник, черги очікування (`waitq.c`), сигнали (`signal.c`), завантажувач ELF64, м'ютекси (`kernel/proc/mutex.c`).
- `kernel/proc/kobject.c`, `kernel/proc/handle.c` — об'єкти ядра й таблиця handle процесу (паралельна до дескрипторів файлів система можливостей: `h_close`, `h_duplicate`, `h_replace`, `h_wait_one`, `h_wait_many`, `h_signal`, `h_info`, `event_create`; виклики від 1001, бібліотека — `kernel/include/shared/handle.h`).
- `kernel/proc/ktimer.c`, `kernel/proc/channel.c`, `kernel/proc/vmo.c` — таймер (потік ядра `htimer`, одноразовий і періодичний, `h_timer_ack` як `read` у `timerfd`), канал (повідомлення з байтів і handle, що переносяться між процесами; `READABLE`/`WRITABLE`/`PEER_CLOSED`) і VMO (спільна пам'ять: `h_vmo_read`/`h_vmo_write`, `h_vmo_map` — `MAP_SHARED` файла безшляхової `vmofs`); виклики 1010–1021.
- `kernel/proc/handle_fd.c` — міст між дескрипторами й handle: `h_from_fd`, `fd_from_h`; канали, термінали й сокети можна чекати в `h_wait_many` разом з іншими handle.
- `lib/libsys/` — бібліотека `libsys` для програм (`<libsys.h>`, функції `mx_*`, коди `MX_ERR_*`) над усіма викликами handle; див. «libsys: власний API MyOS».
- `kernel/proc/task.c` — handle процесів і потоків: `h_process_self`, `h_thread_self`, `h_process_spawn` (нова програма без `fork`, з явним набором handle, які дитина бере через `h_startup_handles`), `h_process_kill`, `h_process_info`/`h_thread_info` (код виходу); сигнал `TERMINATED` чекається в `h_wait_many`; дитину зі `spawn` прибирає `waitpid` або ядро, коли закрито останній handle на неї. Виклики 1040–1046.
- `kernel/fs/` — VFS (`vfs.c`), дерево при завантаженні (`mount_boot.c`), FAT12/16/32 (`fat.c`), procfs, devfs, tmpfs (і спільна пам'ять `/dev/shm`), канали (`pipe.c`), пробудження `poll` (`poll.c`), термінали (`tty.c`: дисципліна лінії, сесії, `/dev/console`, `/dev/tty`), псевдотермінали (`pty.c`).
- `kernel/drivers/ahci/` — диски SATA (AHCI), `kernel/drivers/nvme/` — диски NVMe, `kernel/drivers/ata/` — IDE, `kernel/drivers/floppy/` — дискета; `kernel/drivers/block/device.c` — таблиця дисків.
- `kernel/drivers/net/e1000.c` — мережева картка Intel e1000; `kernel/drivers/net/r8168.c` — Realtek RTL8111/8168; `kernel/net/` — мережевий стек: `core/` (пристрої `netdev_t` і потік `net` — `dev.c`, буфери пакетів — `netbuf.c`, `loopback.c`), `ethernet/eth.c` (заголовки Ethernet), `ipv4/` (ARP, адреси інтерфейсів — `devinet.c`, маршрути — `route.c`, `ip_input.c`, `ip_output.c`, ICMP, UDP, ping-сокети, сокети `AF_INET` — `af_inet.c`, `ipconfig.c` — `ip=`/`gw=`), загальний шар сокетів (`socket.c`, системні виклики — `socket_syscalls.c`), локальні сокети (`unix.c`), `netinit.c` (запуск і `/proc/net`).
- `kernel/drivers/acpi/` — таблиці ACPI (MADT, FADT, MCFG, HPET), вимкнення через \_S5 і перезавантаження; `kernel/drivers/pci/` — PCI і PCI Express (ECAM).
- `kernel/drivers/video/` — рання консоль ядра (`video.c`: журнал на екрані до старту `consoled` і під час `panic`) і `/dev/fb` для програм (`fbdev.c`); `kernel/drivers/input/` — пристрої вводу як канали (`mx_input_connect`, потік ядра `input`); `kernel/drivers/x86/serial.c` — COM1 як термінал `/dev/ttyS0`.
- `kernel/proc/init.c` — останні кроки ядра в pid 1 і вибір init (`init=`); `apps/init/` — програма `init` (на диску `/apps/core/init`, як і `seatd` та `consoled`), `apps/init/init.cfg` — її конфіг; `apps/seatd/` — роздача екрана й вводу сеансам (служба `seat` реєстру init), `apps/consoled/` — текстові консолі.
- `apps/compositor/` — композитор (віконний сервер), `lib/libgui/gui.c` — бібліотека для його клієнтів, `apps/shell/` — оболонка робочого столу (панель і меню «Пуск»), `apps/term/` — термінал у вікні.
- `lib/libc/` — бібліотека C для програм, `lib/libc/crt/crt0.c` — точка входу `_start`.
- `kernel/tools/gen-ksyms.sh` — таблиця символів ядра (імена функцій у `panic`), `test/` — окремі сценарії перевірки.

Ресурси зберігаються поруч із кодом. Налаштування `init` та DNS лежать у `apps/init/` і `apps/netd/`, файли `.desktop` — поруч із програмами, шпалери — в `apps/shell/assets/`, а мікропрограми Wi-Fi — в `kernel/drivers/net/firmware/`. Скрипт `tools/stage-resources.sh` розкладає ці файли в `/config` та `/assets` для дискових образів і USB.

Опис змін і відомих обмежень: `FIXES.md`.

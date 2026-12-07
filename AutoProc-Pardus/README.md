# AutoProc-Pardus

**Süreç İzleme ve Güvenli Kurtarma Asistanı**

AutoProc-Pardus, Linux tabanlı sistemlerde süreçleri `/proc` üzerinden izleyen; yüksek CPU kullanımı, zombie ve D-state gibi durumları algılayan; güvenlik kontrollerinden sonra kontrollü müdahale akışı sunan C tabanlı bir prototiptir.

> **Teslim öncesi:** Hedef Pardus sürümünü, test ortamını ve gerçek Pardus test sonuçlarını bu dosyada belirtin. Pardus üzerinde test yapılmadıysa yapılmış gibi göstermeyin.

## Özellikler

- `/proc` üzerinden PID, PPID, süreç adı, durum ve bellek bilgisi okuma
- Süreç CPU tick farklarından CPU yüzdesi hesaplama
- %80 CPU eşiği ve 3 ardışık tarama ile yüksek CPU algılama
- Zombie ve D-state süreç tespiti
- Süreç sonlanma takibi
- Observer / Controller modüler mimarisi
- Korunan süreçler ve kullanıcı whitelist'i
- Varsayılan dry-run güvenlik modu
- Kontrollü SIGTERM ve bekleme sonrasında SIGKILL yükseltme

## Dizin yapısı

```text
AutoProc-Pardus/
├── Makefile
├── include/
│   ├── controller.h
│   ├── daemon.h
│   ├── log.h
│   └── proc_info.h
└── src/
    ├── observer.c
    ├── controller.c
    ├── daemon.c
    └── log.c
```

## Sistem gereksinimleri

- Linux tabanlı işletim sistemi; hedef platform Pardus GNU/Linux
- GCC
- GNU Make
- Linux `/proc` dosya sistemi
- C11 uyumlu derleyici ve POSIX/Linux süreç API'leri

**Pardus sürümü:** `[Test edilen Pardus sürümünü yazın]`  
**Çekirdek sürümü:** `[uname -r çıktısını yazın]`  
**Test tarihi:** `[Tarih]`

## Bağımlılıklar

Projenin temel derlemesi için harici üçüncü taraf C kütüphanesi gerekmemektedir. GCC, GNU Make, standart C kütüphanesi ve Linux/POSIX sistem arayüzleri kullanılır.

## Derleme

Proje kök dizininde:

```bash
make
```

Derleme başarılı olduğunda çalıştırılabilir dosya `build/autoproc` konumunda oluşturulur.

Temiz derleme için:

```bash
rm -f build/autoproc
make
```

## Çalıştırma

```bash
./build/autoproc
```

Süreç bilgilerine erişim için sistemin `/proc` dosya sisteminin etkin olması gerekir. Bazı süreç bilgileri kullanıcı izinleri nedeniyle okunamayabilir.

## Temel test senaryosu

1. Bir terminalde AutoProc-Pardus'u başlatın:

   ```bash
   ./build/autoproc
   ```

2. İkinci terminalde kontrollü CPU yükü oluşturun:

   ```bash
   yes > /dev/null &
   ```

3. AutoProc çıktısında yüksek CPU algılama ve varsayılan dry-run davranışını inceleyin.

4. Test sürecini durdurun:

   ```bash
   kill %1
   ```

> Testleri yalnızca kendinizin başlattığı geçici süreçlerle yapın. Sistem servislerine veya kritik süreçlere sinyal göndermeyin.

## Güvenlik notları

- Varsayılan yapılandırmada `dry_run` etkin olmalıdır.
- Gerçek sinyal gönderimi yalnızca kontrollü testte ve test için oluşturulan süreçlerde denenmelidir.
- Zombie süreçler doğrudan normal bir süreç gibi sonlandırılamaz; ebeveyn sürecin `wait()` / `waitpid()` davranışı önemlidir.
- D-state süreçlere gönderilen sinyaller anında sonlanma garantisi vermez.
- Whitelist ve koruma kontrolleri güvenlik katmanıdır; üretim ortamında kullanmadan önce dağıtıma özgü süreçler için ayrıca doğrulanmalıdır.

## Bilinen kısıtlar

- Pardus sürümü ve test sonuçları ekip tarafından doldurulmalıdır.
- D-state senaryosu her sistemde güvenli ve tekrarlanabilir biçimde üretilemeyebilir.
- CPU eşiği ve tarama sayısı sabit değerlerdir.
- Daemon modu ve log davranışı son teslim sürümünde ekip tarafından doğrulanmalı ve burada açıklanmalıdır.

## Grup üyeleri

- `[Ad Soyad – Öğrenci No]`
- `[Ad Soyad – Öğrenci No]`

## Lisans ve kaynaklar

Proje kapsamında Linux `/proc` ve POSIX/Linux sistem çağrıları kullanılır. Başlıca başvuru kaynakları:

- https://docs.kernel.org/filesystems/proc.html
- `proc(5)`, `proc_pid_stat(5)`, `kill(2)`, `waitpid(2)`, `signal(7)`, `sysconf(3)` man sayfaları
- GCC ve GNU Make dokümantasyonu

## Yapay zekâ kullanımı

Yapay zekâ araçlarından mimari tartışma, kod açıklama/hata ayıklama, test senaryosu tasarımı ve dokümantasyon taslağı hazırlama amacıyla destek alınmıştır. Nihai kod, testler ve teslim içeriği ekip tarafından gözden geçirilmelidir.

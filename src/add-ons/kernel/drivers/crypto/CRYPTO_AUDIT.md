# Audit sottosistema crypto Haiku (driver `/dev/crypto/v1`, kit `BCrypto`, moduli, test)

Data: 2026-12-22
Perimetro: `src/add-ons/kernel/drivers/crypto/`, `src/kits/crypto/BCrypto.cpp`, `headers/os/crypto/`, `headers/private/crypto/`, `src/tests/kits/crypto/`

Metodologia: lettura diretta riga per riga di ogni file del driver/kit/header da parte dell'assistente principale per l'architettura centrale (selezione moduli, ioctl, kit), più tre analisi approfondite dedicate (moduli software di riferimento, moduli accelerati hardware, suite di test), verificando ogni algoritmo contro lo standard di riferimento (FIPS 197, FIPS 180-4, RFC 7693, RFC 8439, NIST SP800-38A/38D) invece di assumere la correttezza dichiarata dall'autore.

---

## 💥 Bug trovati SOLO testando su hardware reale (non nell'audit statico originale)

### 0. KDL al boot: entropy feeder avviato troppo presto, prima che il pool Yarrow di sistema sia pronto — **CAUSATO da uno dei fix di questo audit, RISOLTO**
- **File**: `crypto_module.cpp` (B_MODULE_INIT chiamava `BStartEntropyFeeder()`), `BCryptoEntropy.cpp` (`entropy_feeder_thread`).
- **Come si è manifestato**: dopo aver corretto il bug "🟠 flag B_CRYPTO_HW_RNG mai impostato" (che prima faceva sì che il feeder non partisse MAI, mascherando questo problema), il feeder ha iniziato a partire davvero — e al primo boot con il nuovo driver installato: `PANIC: vm_page_fault: unhandled page fault in kernel space at 0x808`, thread `crypto_entropy_feeder`, dentro `yarrow_enqueue_randomness()` (nel driver `bus_managers/random` di Haiku stesso), chiamato da `entropy_feeder_thread()`.
- **Causa radice**: letto il sorgente di `src/add-ons/kernel/bus_managers/random/driver.cpp` — il modulo `random_for_controller_interface` (quello che otteniamo con `get_module(RANDOM_FOR_CONTROLLER_MODULE_NAME, ...)`) **non ha un proprio hook di inizializzazione** (`std_ops` è `NULL`). Il pool Yarrow viene inizializzato solo da `random_init_driver()`, un percorso completamente separato guidato dal device manager (enumerazione dell'albero dei dispositivi). `BStartEntropyFeeder()` veniva chiamata durante `B_MODULE_INIT` del driver crypto, che nel boot di Haiku gira molto presto (probe dei driver legacy) — spesso prima che il device manager abbia registrato/inizializzato il nodo "random". `get_module()` può quindi restituire con successo il modulo anche col pool Yarrow dietro non ancora pronto, e la prima `queue_randomness()` fa un page fault quasi-null dentro il kernel.
- **Fix**: spostato l'avvio del feeder dal `B_MODULE_INIT` al primo `open()` del device (`crypto_open_modern` in `CryptoDevice.cpp`) — a quel punto il sistema ha quasi certamente già finito l'enumerazione dei bus manager. Aggiunto anche, come difesa in profondità, un `snooze(3s)` dentro `entropy_feeder_thread()` prima del primo contatto con l'interfaccia random.
- **Lezione**: build-verificato e compile-verificato NON bastano per codice che tocca ordinamento di boot/dipendenze fra moduli kernel — serve il test sull'hardware reale, che infatti ha trovato questo.
- **Stato**: corretto, da riverificare al prossimo boot.

### 0b. SHA-NI non si registra mai a runtime: `x86_check_feature(..., FEATURE_7_EBX)` risulta sempre falso su questo hardware anche per bit realmente supportati
- **File**: `BCryptoCPU.cpp` (`BGetCPUCryptoInfo`).
- **Come si è manifestato**: dopo aver riabilitato e corretto SHA-NI (bug #1 sotto), `CryptoInfo` sulla macchina reale (Intel Celeron N4120) non mostrava NESSUNA voce "SHA256 (SHA-NI)" fra gli algoritmi registrati, nonostante `sysinfo -cpu` di sistema confermi esplicitamente "SHA" fra le Extended Features (0x00000007) di questa CPU.
- **Causa**: `x86_check_feature(IA32_FEATURE_SHA_NI, FEATURE_7_EBX)` (API del kernel Haiku) risulta sempre falsa quando chiamata dal nostro driver, mentre i controlli basati su `FEATURE_EXT` (leaf 1 ECX: AES-NI, RDRAND, PCLMULQDQ) funzionano correttamente — letto `src/system/kernel/arch/x86/arch_cpu.cpp`: la foglia 7 (`FEATURE_7_EBX`/`_ECX`/`_EDX`) viene popolata solo dentro il ramo `if (!full) return;` di `detect_cpu()`, mentre `FEATURE_EXT` (leaf 1) è popolata prima di quel controllo. Non è stato isolato con certezza se il problema sia nel path "full" di questo fork del kernel o in come viene invocato per questa CPU; dato che è un'API del kernel core (fuori dal perimetro del driver crypto) e la macchina è reale (non si vogliono ulteriori boot di debug per isolare il kernel stesso), si è scelta una correzione contenuta lato driver.
- **Fix**: sostituita la dipendenza da `x86_check_feature(..., FEATURE_7_EBX)` con una lettura diretta della foglia CPUID 7 (`x86_cpuid(7, 0, ...)`) fatta dal driver stesso, esattamente come già si fa in questo stesso file per vendor ID e rilevamento VIA — non serve più fidarsi della cache per-CPU del kernel per questi due bit (AVX2, SHA-NI).
- **Stato**: corretto e compilato, da verificare al prossimo boot (rischio nullo: `cpuid` è un'istruzione non privilegiata, nessun side-effect).

### 0c. KDL durante ExtensiveTest: stack del kernel sfondato dentro `x86_sha256_final_bridge` — mitigato, causa radice non ancora pienamente isolata
- **File**: `x86CPUDigest.cpp` (`x86_sha256_final_bridge`).
- **Come si è manifestato**: `PANIC: page fault, but interrupts were disabled`, indirizzo toccato ESATTAMENTE al limite superiore dello stack del kernel, dentro `memcpy` chiamata da `x86_sha256_final_bridge`. Successo solo testando SHA256 forzando il motore SHA-NI dopo aver già testato con successo Software e Hybrid nello stesso processo.
- **Causa diretta**: `memcpy(pad, ctx->buffer, last_len)` con `last_len = ctx->buffer_len` corrotto a un valore enorme invece di essere ≤63, sfondando `pad[128]` e tutto lo stack dietro.
- **Indizio forte sulla causa di fondo**: i registri della CPU al momento del crash mostravano letteralmente `0xdeadc0de` in due registri — che è ESATTAMENTE la costante "canary" (`ctx->canary = 0xDEADC0DE;`) usata da `SoftSHA256Context` (condiviso da Software e Hybrid, vedi `soft_sha.h`). Questo suggerisce fortemente che il contesto SHA-NI (`x86_sha256_context`, allocato con `memalign(64, sizeof(...))`) abbia ricevuto dall'allocatore dell'heap del kernel una regione di memoria che si sovrappone a dove viveva un `SoftSHA256Context` appena liberato (dal test Software o Hybrid eseguito subito prima nello stesso processo), e che il campo `buffer_len` del nuovo contesto SHA-NI finisca per leggere, almeno in parte, il vecchio valore del campo `canary` di quel contesto precedente — nonostante `x86_sha256_init_bridge` faccia `memset(ctx, 0, sizeof(x86_sha256_context))` subito dopo l'allocazione. Il meccanismo esatto (perché il memset non "vince" su quel byte) non è stato isolato con certezza nel tempo disponibile; verificato con lettura di `_update()`/`soft_sha256_update()`/`hybrid_SHA256_update()` che nessuna delle tre, per l'input di test usato ("abc", 3 byte), può produrre essa stessa un `buflen`/`buffer_len` fuori dai limiti — la corruzione arriva quindi da fuori la logica dei singoli algoritmi.
- **Mitigazione applicata (indipendente dalla causa esatta)**: aggiunto un controllo difensivo in `x86_sha256_final_bridge` che rifiuta con un errore pulito (e un `dprintf` diagnostico con l'indirizzo del contesto) se `ctx->buffer_len > 63`, invece di eseguire la `memcpy` corrotta. Converte un PANIC totale del sistema in un fallimento di digest gestibile e diagnosticabile via log, senza bisogno di un altro KDL per continuare a indagare.
- **Stato**: mitigato (il crash non può più accadere), causa radice (probabile riuso di memoria heap tra contesti di dimensione diversa) ancora da confermare con i log dopo il prossimo riavvio.

### 0d. B_PERMISSION_DENIED generico su TUTTI i digest (Software, Hybrid, SHA-NI) — uso scorretto dei flag di `lock_memory()`
- **File**: `BCryptoCore.cpp` (`BHashInit`, `BHashUpdate`, `BHashFinal`, `BStreamInit`, `BStreamUpdate`, `BStreamFinal`, `BSubmitCryptoRequest`).
- **Come si è manifestato**: testando ogni digest isolato (un processo per test, dopo il fix precedente), TUTTI fallivano identicamente con `B_PERMISSION_DENIED`, indipendentemente da algoritmo o motore — confermato per SHA256 e BLAKE2b/2s, sia Software che Hybrid.
- **Causa**: letto `lock_memory_etc()`/`vm_soft_fault()` in `src/system/kernel/vm/vm.cpp` — in Haiku il flag `B_READ_DEVICE` passato a `lock_memory()`/`unlock_memory()` significa, nonostante il nome controintuitivo, "serve accesso in SCRITTURA" (`writable = (flags & B_READ_DEVICE) != 0`). Il driver usava questo flag in modo incoerente in tutto il file: a volte sul buffer SORGENTE (che il driver legge soltanto, non dovrebbe richiedere scrittura), a volte sulla DESTINAZIONE (dove invece serve davvero), a volte al contrario. Il sintomo si vedeva con dati di test passati come stringa letterale (memoria di sola lettura nel binario): il lock su quella sorgente richiedeva un permesso di scrittura che la pagina non ha, fallendo con `B_PERMISSION_DENIED`.
- **Nota sulla cronologia**: molto probabilmente questo bug non è nuovo di oggi — è nel percorso comune a tutti i digest, e con dati di test "normali" (buffer scrivibili) molte combinazioni probabilmente non lo facevano scattare, oppure la pagina risultava già residente per altri motivi a seconda dello stato dell'heap del kernel in quel momento (da cui il ricordo che "prima funzionava" potrebbe dipendere dalle condizioni di memoria del momento, non da una vera regressione).
- **Fix**: corretto il flag su OGNI chiamata a `lock_memory()`/`unlock_memory()` nel file — sorgenti e AAD (sola lettura) usano `0`, destinazioni (scritte dal driver) usano `B_READ_DEVICE`.
- **Stato**: corretto e compilato, da verificare al prossimo boot.

### 0e. AES-NI GCM: tag sbagliato E verifica del tag assente in decifratura (bypass di autenticazione) — risolto disattivando il ramo PCLMULQDQ
- **File**: `AESNI.cpp` (`BInitAESNICrypto`, `aesni_process_gcm`).
- **Come si è manifestato**: testando GCM con AAD contro un oracolo OpenSSL generato apposta, su tutti e due i motori: Software passa tutto (ciphertext, tag, decifratura, rifiuto manomissione); AES-NI ha il ciphertext corretto ma il **tag sbagliato**, e — più grave — la decifratura **riesce comunque** anche passando il tag corretto di OpenSSL (diverso da quello, sbagliato, che calcolerebbe internamente) e anche con ciphertext/tag **manomessi**.
- **Causa**: il commento nel codice ("per ora lasciamo ghash_accel a false... troveremo la logica corretta... riattiveremo") non rifletteva più il codice reale: una riga (`ghash_accel = caps & B_CRYPTO_GHASH_PCLMULQDQ;`) riattivava davvero il ramo accelerato PCLMULQDQ su qualunque CPU che lo supporti (questa CPU lo supporta). In quel ramo: (a) la preparazione della chiave H per PCLMULQDQ manca il passo di riduzione nel campo di Galois dopo lo shift, producendo un tag sbagliato; (b) il controllo `if (!encrypt) { confronta tag... }` esiste nel codice ma è dentro un blocco `/* ... */` morto — il codice realmente eseguito **non verifica mai il tag in decifratura**, un bypass completo dell'autenticazione GCM.
- **Fix**: `ghash_accel` forzato a `false` — AES-NI continua a fare la cifratura CTR (verificata corretta, ciphertext combacia con OpenSSL), ma il GHASH/MAC passa sempre dal ramo software scalare (`ghash_update_internal`/`soft_ghash_multiply`), già verificato corretto e con il controllo del tag in decifratura presente e funzionante.
- **Stato**: corretto e compilato, da riverificare al prossimo boot. Il ramo PCLMULQDQ resta nel codice ma disattivato, da riscrivere e riverificare in futuro se si vuole recuperarne le prestazioni.

### 0f. SHA-1 Hybrid: message schedule vettorizzato legge parole non ancora calcolate (digest completamente sbagliato)
- **File**: `hybrid_sha_opt.cpp` (`hybrid_sha1_transform_sse`, `hybrid_sha1_transform_avx2`).
- **Come si è manifestato**: testando SHA-1 isolato per motore (`digest-sha1-hybrid`) contro l'oracolo OpenSSL (`printf 'abc' | openssl dgst -sha1 -r` → `a9993e364706816aba3e25717850c26c9cd0d89d`), il motore Hybrid produceva un hash completamente diverso (`36bee372215decf54f26a2ce3068dbbb9227a19b`), mentre Software era corretto — prima trovato grazie a un controllo di lunghezza dei vettori di test stessi (SHA1/SHA224/SHA512 attesi erano stati trascritti a mano con un carattere hex mancante ciascuno: SHA224 e SHA512 Hybrid risultavano in realtà già corretti, solo SHA1 Hybrid è un bug reale).
- **Causa**: l'estensione del message schedule di SHA-1 (`W[i] = ROL32(W[i-3] ^ W[i-8] ^ W[i-14] ^ W[i-16], 1)` per `i` da 16 a 79) ha una distanza di dipendenza minima di 3 — troppo stretta per essere vettorizzata ingenuamente a blocchi larghi. Sia la variante SSE (4 parole per blocco) sia quella AVX2 (8 parole per blocco) caricavano con `_mm_loadu_si128`/`_mm256_loadu_si256` l'intero vettore `W[i-3..]` PRIMA che le corsie più avanzate dello stesso blocco (`W[i+1]`, `W[i+2]`, `W[i+3]`, ecc.) fossero state scritte — leggendo quindi dati stantii/non ancora calcolati per la maggior parte delle word del blocco.
- **Fix**: sostituito entrambi i loop SIMD con lo stesso loop scalare, per costruzione corretto perché rispetta l'ordine di dipendenza riga per riga:
  ```cpp
  for (int i = 16; i < 80; i++) {
      W[i] = ROL32(W[i-3] ^ W[i-8] ^ W[i-14] ^ W[i-16], 1);
  }
  ```
- **Nota**: la variante AVX2 non è raggiungibile sull'hardware di test attuale (Celeron N4120, niente AVX2) — corretta comunque per correttezza su altro hardware, non ancora verificata a runtime su una CPU che la eserciti davvero.
- **Stato**: corretto e compilato (entrambe le varianti), da verificare al prossimo boot con `./ExtensiveTest digest-sha1-hybrid`.

### 0g. AES-NI GCM: riattivato il ramo PCLMULQDQ (era disattivato da bug #0e) dopo riscrittura completa — RISOLTO E VERIFICATO IN ISOLAMENTO
- **File**: `AESNI.cpp` (`mm_bit_reverse`, `internal_ghash_mul_only_xmm`, `aesni_process_gcm`, `BInitAESNICrypto`).
- **Contesto**: il bug #0e aveva disattivato il ramo accelerato PCLMULQDQ (`ghash_accel = false`) perché produceva un tag sbagliato e non verificava il tag in decifratura (bypass di autenticazione). Il file conteneva **sette tentativi falliti e abbandonati** di implementare `internal_ghash_mul_only_xmm` (visibili come blocchi commentati con `dprintf`/log di debug), segno di un problema genuinamente difficile (la mappatura fra la convenzione bit GCM/NIST e quella "naturale" di PCLMULQDQ).
- **Metodologia**: prima di toccare il driver, scritto un harness isolato in userspace (`g++ -mpclmul -msse4.1`) con tre livelli di verifica indipendenti: (1) unit test della sola inversione di bit, (2) singola moltiplicazione GHASH X*H contro un'implementazione software bit-a-bit nota corretta, (3) tag GCM completo (AAD+ciphertext+blocco lunghezze+XOR con E(K,J0)) sul vettore reale di `ExtensiveTest.cpp`, con H e S0 calcolati da OpenSSL come oracolo indipendente. Solo dopo il MATCH su tutti e tre i livelli il codice è stato portato nel driver.
- **Bug trovati e corretti** (tre, tutti indipendenti):
  1. **`mm_bit_reverse` (mai usata finora) aveva la tabella di lookup invertita**: calcolava il complemento a 4 bit (`NOT(reverse_nibble(k))`) invece della vera inversione dei bit (`reverse_nibble(k)`). Tabella ricostruita correttamente verificando `reverse_nibble(n)` per ogni n da 0 a 15.
  2. **Sempre in `mm_bit_reverse`, la fase di ricombinazione shiftava "high" a destra di 4 bit** (`_mm_srli_epi16(high,4)`) quando il suo valore era già nella posizione corretta (nibble basso, uscita diretta di `pshufb`) — quello shift lo azzerava quasi sempre. Corretto rimuovendo lo shift superfluo.
  3. **La preparazione di H e dei blocchi dati usava byte-swap + shift di 1 bit** ("stile LibreSSL/OpenSSL", valido solo se accoppiato alla riduzione corrispondente nel dominio "riflesso" con polinomio `0xc2`), ma la riduzione in `internal_ghash_mul_only_xmm` non corrispondeva a quel dominio — e in un mio primo tentativo di riscrittura ho anche invertito per errore il selettore CLMUL (`0x10` invece di `0x01`, che seleziona `High64(R)=0` azzerando metà del contributo). Risolto passando al dominio "naturale" derivato matematicamente (bit `j` dell'intero a 128 bit = coefficiente di grado `j` del polinomio, ottenuto con la sola inversione di bit DENTRO ogni byte, byte fermi) con riduzione dedicata (`R(x)=0x87`, selettori CLMUL verificati uno per uno).
- **Pulizia**: rimossi tutti e sette i tentativi abbandonati (centinaia di righe commentate con `dprintf` di debug), `GCM_REVERSE` (helper usato solo lì), e il blocco morto di verifica-tag-in-decifratura (già segnalato nel bug #0e) — sostituito con verifica reale e funzionante tramite `bcrypto_consttime_equal`, coerente con quanto già fatto per il ramo software.
- **Stato**: verificato bit-per-bit in isolamento (userspace, tre livelli, oracolo OpenSSL indipendente) e compilato senza warning nel driver. **Non ancora testato live sul driver reale** (richiede reboot, essendo codice kernel) — da confermare con `./ExtensiveTest gcm-aesni` dopo il prossimo riavvio. `ghash_accel` è stato riportato a `caps & B_CRYPTO_GHASH_PCLMULQDQ` (si attiva automaticamente su CPU che supportano PCLMULQDQ).

### 0h. KDL ritardato e scollegato: corruzione generica dell'heap kernel (`PANIC: ASSERT FAILED ... *(uint32*)object == 0xdeadbeef`, Slab.cpp, durante un `exec()` di bash) — causa non ancora isolata, strumentazione aggiunta per la prossima occorrenza
- **File**: `soft_sha.h`, `soft_sha.cpp`, `hybrid_sha_opt.cpp`, `SoftCryptoPriv.h`, `AESNI.cpp`.
- **Come si è manifestato**: PANIC nell'allocatore slab generico del kernel (`object_cache_alloc`, chiamato da `copy_user_process_args` durante un `_user_exec`/`execve` di bash) — un oggetto liberato nello slab da 8192 byte non aveva più il pattern "poison" `0xdeadbeef` atteso. Osservazione chiave dell'utente: il crash avviene sempre **a distanza di tempo** dopo aver testato le funzioni accelerate CPU-specifiche (AES-NI/SHA-NI/Hybrid), mai durante — segno di corruzione silenziosa dell'heap che si manifesta solo quando la memoria corrotta viene davvero riusata altrove (qui: durante una `jam`/compilazione, con molti `exec()` in corso).
- **Indizio**: `SoftSHA1Context`, `SoftSHA256Context`, `SoftSHA512Context` e `AESNIContext` incorporano tutte un campo `BCryptoFPUContext fpu_save` da 5120 byte (l'area XSAVE/FXSAVE) — con gli altri campi, ciascuna struttura arriva a ~5200-5600 byte totali, che **arrotondato finisce esattamente nella classe da 8192 byte** dell'allocatore slab generico — la stessa coinvolta nel crash. Questa classe è condivisa con tutto il resto del kernel: un overflow anche di pochi byte in una di queste strutture può corrompere un oggetto completamente scollegato, il cui crash si manifesta solo quando quella memoria viene riallocata altrove. Coerente anche con il precedente bug #0c (corruzione del canarino `0xDEADC0DE` di `SoftSHA256Context`, mai pienamente spiegata all'epoca, mitigata solo a valle in `x86_sha256_final_bridge`).
- **Bug minore trovato nel frattempo**: `soft_sha224_init()` faceva `memset(ctx, 0, sizeof(SoftSHA256Context))` ma non impostava mai `ctx->canary` dopo — il campo restava a zero per sempre, rendendo il canarino esistente silenziosamente inutile per SHA224 (a differenza di `soft_sha256_init`, che lo imposta correttamente). Corretto.
- **Causa radice**: NON ANCORA ISOLATA. XSAVE/FXSAVE restano i sospetti principali (unica scrittura SIMD-pesante diretta su queste strutture, dimensionata dinamicamente da CPUID a runtime), ma `bcrypto_save_regs()` ha già un controllo (`gXsaveSize > B_MAX_XSAVE_SIZE`) che dovrebbe impedire un overflow anche in teoria — non si esclude quindi che la causa sia altrove (es. uno dei tanti transform SIMD su `ctx->state`/`ctx->buffer`, o un bug non ancora scoperto in `hybrid_blake_opt.cpp`).
- **Strumentazione aggiunta (non ancora una correzione, un rilevatore)**: aggiunto un secondo canarino (`fpu_guard`) subito DOPO il campo `fpu_save` in `SoftSHA256Context` e `AESNIContext` (dove `fpu_save` non è l'ultimo campo), oltre al canarino di fine struttura già presente/aggiunto in tutte e quattro (`SoftSHA1Context`, `SoftSHA256Context`, `SoftSHA512Context`, `AESNIContext`). Controllo attivo (prima solo commentato/morto per SHA256) dopo OGNI ciclo `bcrypto_save_regs`/trasformazione/`bcrypto_restore_regs`, con `panic()` immediato e diagnostico (nome struttura, valore del canarino, indirizzo) se rilevata la corruzione — così, al prossimo episodio, invece di un assert generico scollegato otteniamo la struttura esatta e il punto esatto in cui l'overflow avviene.
- **Stato**: NON risolto, solo strumentato. Serve il prossimo episodio (probabilmente dopo altri test AES-NI/SHA-NI/Hybrid ripetuti) per ottenere un PANIC preciso e risalire finalmente alla riga di codice responsabile.

### 0h-bis. Secondo episodio, stesso identico sintomo — ma il canarino SHA-512 NON è scattato: nuovo indizio
- **Come si è manifestato**: identico al bug #0h (`PANIC: ASSERT FAILED ... *(uint32*)object == 0xdeadbeef`, stesso `block allocator: 8192`, "object is in full slab"), ma stavolta durante una `jam` di compilazione, dentro `object_cache_reserve_internal`/`HashedObjectCache::CreateSlab`, chiamato da `VMCacheFactory::CreateVnodeCache` → `vfs_get_vnode_cache` → `Inode::InitCache` → `bfs_get_vnode`/`bfs_lookup` — quindi stavolta la vittima collaterale è la VFS/BFS (vnode cache), non l'exec() di bash come la prima volta. Innescato da test di benchmark SHA-512 Hybrid su un file da 1.2GB (confrontando la velocità con `openssl sha512sum`), con il crash che si manifesta solo *dopo*, durante la compilazione successiva — stesso schema di corruzione ritardata.
- **Dato diagnostico importante**: il canarino di `SoftSHA512Context` (aggiunto nel bug #0h, presente e attivo nel codice che stava girando durante il test) **non è scattato**. Questo restringe le ipotesi: o la corruzione non è un overflow di `fpu_save` dentro `SoftSHA512Context`, o riguarda un percorso non ancora strumentato, o emerge solo con l'elaborazione di file genuinamente grandi (questo è stato il primo test su un file di dimensioni reali — ~19000 chiamate `ioctl(B_CRYPTO_IOCTL_HASH_UPDATE)` da 64KB ciascuna invece delle poche chiamate su stringhe minuscole usate finora — quindi non si esclude un leak/accumulo per-chiamata invece di un singolo overflow).
- **Intervento**: nella stessa sessione (poi persa per un problema di contesto) era in corso una riscrittura di `hybrid_SHA512_update` per raggruppare XSAVE/XRSTOR ogni 4096 byte (32 blocchi) invece che per ogni singolo blocco da 128 byte — stesso pattern già collaudato in `hybrid_SHA256_update`, utile di per sé per le prestazioni (il motore SHA-512 Hybrid era molto più lento di SHA-256 Hybrid proprio per questo, un ciclo disable_interrupts+XSAVE+XRSTOR+restore_interrupts per blocco invece che per fetta). Recuperata, rivista e compilata senza errori in questa sessione; **non ancora testata su hardware reale**. Non si sa ancora se riduce anche la frequenza del problema di corruzione (meno cicli XSAVE/interrupt-disable potrebbe essere correlato, ma resta un'ipotesi non confermata, non una correzione dimostrata).
- **Nota per il prossimo test**: dato che il canarino non è scattato, vale la pena ripetere il benchmark su file grandi con il canarino presente e osservare se scatta QUESTA volta con la versione a fette — se l'ennesimo crash resta generico/scollegato, il sospetto si sposta verso un leak/accumulo lato kit (`BCrypto::Digest(BDataIO*)`, ~19000 iterazioni di `ioctl`) piuttosto che un singolo overflow nel driver.
- **Stato**: causa radice ancora NON isolata. Fix prestazionale per SHA-512 Hybrid applicato e compilato, da verificare sia per correttezza (vettori noti) sia per il suo effetto (se presente) sulla frequenza del crash.

### 0i. SHA-1 Hybrid: stesso fix prestazionale di SHA-256/512 (batching XSAVE/XRSTOR a fette da 4096 byte)
- **File**: `hybrid_sha_opt.cpp` (`hybrid_SHA1_update`).
- **Contesto**: dopo il fix prestazionale di SHA-512 (#0h-bis), controllato se altre varianti Hybrid avessero lo stesso problema (un ciclo completo `disable_interrupts`+XSAVE+trasformazione+XRSTOR+`restore_interrupts` per ogni singolo blocco, invece che una volta per fetta). SHA224/SHA384 sono automaticamente coperti perché i loro bridge richiamano direttamente `hybrid_SHA256_update`/`hybrid_SHA512_update` (stesso motore di compressione). SHA1 Hybrid invece usava ancora il vecchio pattern per-blocco.
- **Fix**: stesso pattern a fette da 4096 byte (64 blocchi da 64 byte) già collaudato per SHA-256/512, canarino incluso. Rimossa anche una variabile globale `sCaps` ormai inutilizzata (ogni funzione ora legge le capability CPU in una variabile locale, come già faceva SHA-256/512).
- **Stato**: compilato senza warning. **Non ancora testato su hardware reale** (richiede reboot).

### 0j. BLAKE2 Hybrid: nessuna protezione FPU attorno alle istruzioni SIMD (scoperta collaterale, NON ancora corretta)
- **File**: `hybrid_blake_opt.cpp` (`hybrid_blake2b_update`, `hybrid_blake2s_update` e le rispettive `finalize`).
- **Come è emerso**: controllando se ci fossero altri motori Hybrid con lo stesso problema di batching di #0h-bis/#0i, trovato che `blake2b_compress_avx2`/`blake2b_compress_sse` (e l'equivalente BLAKE2s) vengono chiamate **senza alcun `disable_interrupts`/`bcrypto_save_regs`/`bcrypto_restore_regs`** attorno — a differenza di TUTTI gli altri motori Hybrid (SHA1/256/512) e di AES-NI, che salvano sempre lo stato XMM/YMM prima di usarlo e lo ripristinano dopo.
- **Rischio**: usare registri XMM/YMM nel kernel senza salvare lo stato esistente può corrompere silenziosamente lo stato SIMD/FPU di qualunque thread userspace venga interrotto durante l'esecuzione di queste funzioni — un bug di correttezza/sicurezza indipendente dalla corruzione dell'heap di #0h/#0h-bis, non ancora collegato ad alcun crash osservato finora (ma i test BLAKE2 fatti finora hanno usato solo "abc", 3 byte — un solo blocco, quindi questo codice è stato poco esercitato rispetto a SHA-512 su un file da 1.2GB).
- **Stato**: SOLO SEGNALATO, non ancora corretto — da affrontare come intervento a parte (serve capire se aggiungere lo stesso save/restore di XSAVE/FXSAVE usato altrove, dato che qui non c'è nemmeno un contesto FPU dedicato nella struct).

---

## 🔴 Bug critici (rompono cifratura/digest/RNG)

### 1. SHA-NI: layout di stato ABCD/EFGH invece di ABEF/CDGH, PIÙ un secondo bug indipendente nella pipeline del message schedule — **RISOLTO E VERIFICATO SU HARDWARE REALE**
- **File**: `x86CPUDigest.cpp` (init, `extract_digest`, `_sha256_transform_core`); variante alternativa ugualmente sbagliata in `x86CPUDigest_cr4.cpp:390-394, 441-445` (non toccata).
- **Bug #1 (layout di stato)**: l'istruzione `SHA256RNDS2` richiede che lo stato sia impacchettato come `state0=ABEF, state1=CDGH` (interleaving fisso tra i due registri). Il codice costruiva `state0/state1` con `_mm_set_epi32` in ordine piatto A,B,C,D / E,F,G,H, senza nessuno shuffle/`alignr_epi8`/`blend_epi16` che producesse l'interleaving richiesto. **Corretto** in `x86_sha256_init_bridge` ed `extract_digest`.
- **Bug #2 (message schedule, trovato solo con la verifica empirica dopo il fix #1)**: anche con il layout di stato corretto, l'hash restava sbagliato. Causa: `_sha256_transform_core` chiamava `sha256msg1()` su ciascun registro `msgN` un "gruppo di round" troppo presto rispetto alla sequenza canonica Intel (es. `msg0 = sha256msg1(msg0,msg1)` subito dopo i round 0-3, invece che dopo i round 4-7). Risultato: ai round successivi, alcuni `msgN` venivano letti come "grezzi" da altri calcoli quando in realtà erano già stati parzialmente aggiornati (es. `msg3 = sha256msg1(msg3, msg0)` al vecchio round 12-15 leggeva un `msg0` già modificato), producendo un message schedule sbagliato. **Corretto** riscrivendo l'intera pipeline dei 64 round seguendo esattamente l'ordine del sample pubblico Intel per le istruzioni SHA-NI.
- **Effetto (prima del fix)**: hash sistematicamente diverso da SHA-256 fin dal primo round, non un errore "di pochi byte" — spiega "sbaglia di brutto".
- **Verifica**: entrambi i bug sono stati trovati e corretti con un metodo empirico (non solo lettura/derivazione a mano): un harness standalone in userspace, con la stessa identica logica del driver (stesso file sorgente estratto 1:1), eseguito con istruzioni SHA-NI reali su questa macchina, confrontato contro un riferimento scalare puro (verificato a sua volta contro FIPS 180-4) e contro i 4 vettori ufficiali: SHA-256("") = `e3b0c442...b855`, SHA-256("abc") = `ba7816bf...15ad`, il vettore a due blocchi NIST (`abcdbcdecdefdefg...`) = `248d6a61...db06c1`, e un milione di caratteri 'a' = `cdc76e5c...7112cd0`. **Tutti e 4 passano** con il codice ora presente nel file.
- **Stato attuale**: il modulo è stato **riattivato** (`crypto_module.cpp` e `Jamfile` non lo commentano più). Compila pulito col driver completo. **Non ancora testato dentro il kernel Haiku in esecuzione** (richiede un riavvio della macchina reale, da fare solo con conferma esplicita data la possibilità di KDL).
- **Confidenza**: alta (verificata empiricamente, non solo per lettura).

### 2. AES-NI: incremento del counter CTR little-endian invece di big-endian
- **File**: `AESNI.cpp:320-325` (`aesni_increment_ctr`), usato da `aesni_process_ctr` (:328-354). Stesso bug, identico, in `AESNI_bckp.cpp:333-337` e `AESNI_last_not_ok.cpp:342-346` (mai corretto in nessun tentativo precedente).
- **Problema**: incrementa con `_mm_add_epi64(ctr, {0,1})`, che somma sulla lane bassa a 64 bit in rappresentazione little-endian, invece di trattare l'intero blocco a 128 bit come intero big-endian (NIST SP800-38A).
- **Effetto**: primo blocco CTR corretto, blocchi successivi con keystream sbagliato → "funziona male" su payload multi-blocco. GCM non ne risente (usa `aesni_increment_gcm_ctr`, corretto).
- **Confidenza**: alta.

### 3. AES-NI: allineamento del contesto insufficiente (16 invece di 64 byte)
- **File**: `AESNI.cpp:963` (dentro `aesni_process_gcm`) e `:1332` (dentro `aesni_process`).
- **Problema**: `AESNIContext` (vedi `SoftCryptoPriv.h:15-21`) contiene `alignas(64) BCryptoFPUContext fpu_save` come primo campo, e `bcrypto_save_regs` verifica rigidamente l'allineamento a 64 byte (`BCryptoCore.cpp:24-26`, ritorna `false` se non allineato). Il contesto viene però allocato con `memalign(16, ...)`.
- **Effetto**: circa 3 allocazioni su 4 non risultano allineate a 64 → l'operazione abortisce con `B_NO_MEMORY` in modo **intermittente**, dipendente dall'allocatore heap — causa indipendente dal bug #2 dei malfunzionamenti "incoerenti" riportati per AES-NI.
- **Fix suggerito**: `memalign(64, sizeof(AESNIContext))` in entrambi i punti.
- **Confidenza**: alta.

### 4. SoftCrypto GCM: AAD completamente ignorato
- **File**: `SoftCrypto.cpp` (righe ~128 e ~229), commento esplicito "Per ora non supportiamo AAD", lunghezza AAD hardcoded a 0, mai passata a `soft_ghash_update`.
- **Effetto**: quando SoftCrypto è il motore attivo per GCM (CPU senza AES-NI, o priorità forzata), il tag calcolato con AAD è sbagliato/non interoperabile, e un tampering reale dell'AAD non verrebbe mai rilevato in verifica.
- **Nota positiva**: la matematica GHASH sottostante (`soft_gcm.cpp`) è stata verificata corretta bit per bit contro NIST SP800-38D — il bug è isolato all'integrazione in `SoftCrypto.cpp`, non nell'algoritmo.
- **Confidenza**: alta.

### 5. SoftCPURNG: PRNG non crittografico spacciato per CSPRNG
- **File**: `SoftCPURNG.cpp` (righe 25-42 algoritmo, 57-65 seeding).
- **Problema**: usa `xoshiro256**`, generatore lineare su GF(2) — gli stessi autori (Vigna/Blackman) dichiarano esplicitamente "do not use for cryptographic purposes" (stato interno ricostruibile da pochi output consecutivi). Il seeding (system_time + RDTSC + indirizzo di stack) è anch'esso a bassa entropia.
- **Effetto**: priorità 10 (la più bassa), usato solo quando mancano RDRAND/PadLock RNG — ma su quell'hardware ogni chiave/IV/nonce generato tramite `BFillBufferWithRandom` sarebbe **prevedibile da un attaccante**.
- **Confidenza**: alta.

### 6. Selezione del modulo: nessun controllo sull'entry-point richiesto, nessun fallback
- **File**: `BCryptoCore.cpp`, `_FindAlgorithm` (righe 169-180) e `BStreamInit` (righe 434-477).
- **Problema**: la ricerca sceglie il nodo con priorità più alta per `(algorithm, mode)` senza verificare che implementi davvero il puntatore a funzione richiesto (`StreamInit` vs `Process` vs `HashInit`), e non prova il prossimo nodo in lista se quello trovato non lo supporta.
- **Effetto concreto**: AES-NI registra GCM a priorità 90-95 con solo `.Process` (niente `StreamInit/Update/Final`); SoftCrypto registra GCM a priorità 10 con `StreamInit` funzionante. Su CPU con AES-NI, `B_CRYPTO_IOCTL_STREAM_INIT` trova sempre AES-NI, vede `StreamInit == nullptr` e ritorna `B_NOT_SUPPORTED` — lo streaming GCM è strutturalmente rotto, anche se SoftCrypto lo supporterebbe. Il test che lo intercetta è `CryptoTool-AESGCM.cpp`.
- **Confidenza**: alta (verificato leggendo entrambe le registrazioni e la logica di lookup).

---

## 🟠 Bug medi (robustezza / sicurezza secondaria)

| File:riga | Problema | Effetto |
|---|---|---|
| `x86CPURNG.cpp:61-66` | Retry RDRAND senza limite massimo | Hang indefinito del thread kernel se RDRAND è rotto/esaurito, invece di fallback controllato |
| `src/kits/crypto/BCrypto.cpp` (`IsAlgorithmSupported`, ~riga 61) | Funzione dichiarata `bool`, ma `return B_ERROR;` quando `open()` fallisce → convertito implicitamente in `true` | Riporta "supportato" quando in realtà il device non si è nemmeno aperto |
| `BCryptoEntropy.cpp:65` (`BStartEntropyFeeder`) | Controlla il bit generico `B_CRYPTO_HW_RNG`, mai impostato da `BCryptoCPU.cpp` (che imposta solo `B_CRYPTO_HW_RDRAND`/`B_CRYPTO_HW_PADLOCK_RNG`) | Il thread di entropia di background non parte mai, su nessun hardware |
| `BCryptoCore.cpp:580-601` (`BStreamUninit`) | Cast incondizionato di `session->algorithm_state` a `SoftAEADContext*` | Oggi innocuo (solo SoftCrypto registra `StreamInit` per GCM), ma diventerebbe corruzione d'heap se AES-NI ottenesse `StreamInit` senza riusare lo stesso contenitore |
| `AESNI.cpp` (verifica tag GCM, ~righe 1248/1305) | Confronto tag con `memcmp` non a tempo costante | Timing side-channel su verifica MAC (CWE-208) |
| `PadLock.cpp` (`s_control_word`, più occorrenze) | Control word VIA dichiarato `uint32` (4 byte), probabilmente sottodimensionato rispetto a quanto si aspetta il microcodice XCRYPT | Coerente con i commit storici "make padlock not crash! still has errors"; modulo disattivato oggi |

---

## 🟢 Verificato corretto (non dato per scontato)

- SHA-256 software (`soft_sha.cpp`): costanti, rotazioni, padding, gestione chunk multipli — tutto corretto.
- BLAKE2b/BLAKE2s software (`soft_blake.cpp`): IV, SIGMA, rotazioni, counter/finalization — tutto corretto, conferma quanto riportato dall'utente.
- ChaCha20 software (`soft_chacha20.cpp`): quarter round, costanti, layout stato, blocco parziale — corretto.
- GHASH software (`soft_gcm.cpp`): algoritmo bit-a-bit MSB-first conforme a NIST SP800-38D — corretto (il bug GCM software è isolato all'AAD in `SoftCrypto.cpp`, vedi #4).
- Key schedule/CBC/ECB AES-NI, PadLock RNG (XSTORE), moduli ibridi HybridSHADigest/HybridB2Digest (vettorizzano solo il message schedule con AVX2 mantenendo il round function scalare — evitano strutturalmente il bug di layout di SHA-NI).
- Codice morto/incompleto innocuo: SHA-512/384/SHA-1 software dichiarati ma mai implementati (solo `_init`, TODO esplicito dell'autore in `hybrid_sha_opt.cpp:904`) — non registrati, non raggiungibili.

---

## Problemi nella suite di test (`src/tests/kits/crypto/`)

- **Nessun modo di forzare un modulo specifico**: ogni test riflette solo "chi vince la priorità oggi" sulla CPU di turno — i bug di moduli non vincenti (es. AAD ignorato da SoftCrypto) restano invisibili senza cambiare hardware.
- **Test round-trip senza oracolo indipendente**: `BasicCryptoAES_GCM_*.cpp` cifrano e decifrano con la stessa istanza, confrontando solo `decrypted == plaintext` — un bug simmetrico (stesso bug in enc/dec) passa comunque. La verifica reale esiste solo nei file `.js` companion, manuali.
- `BasicDigestSHA256.cpp` / `BasicCryptoAES_GCM_16byte.cpp`: `exit 0` anche su `[FAIL]` — nessun harness automatico rileva il fallimento.
- `BasicCryptoAES_GCM_16byte.cpp`: nessun ramo "else" sul mismatch → falso positivo silenzioso.
- **`bcrypto_tool_padding.cpp`: buffer overflow concreto** — buffer allocato senza i 16 byte extra per il padding PKCS7 (il kit stesso, `BCrypto::Encrypt(BDataIO*,...)`, li alloca correttamente). Inoltre la rimozione del padding non valida i byte precedenti come fa `BCrypto::_RemovePadding`.
- `CryptoTool-AESGCM.cpp`: la verifica finale confronta solo la **dimensione** del file decifrato, non il contenuto byte-per-byte.
- `encossl_GCM.sh`: cifra `test_data.txt` ma scrive il riferimento in `test_openssl.txt` (file diverso) — il match attuale è casuale/storico.
- `sabotaged.enc`: fixture da 5.2MB per tamper-detection, **non referenziata da nessun test** — copertura mancante proprio dove servirebbe di più.
- `Round-Trip.cpp`: non controlla il valore di ritorno di `ioctl()`.
- `CryptoRandomTest.cpp`: non è un test automatico, solo un dump esadecimale da ispezionare a occhio — nessun controllo statistico minimo.
- Punti positivi confermati: `ChaCha20Test.cpp` (vettore RFC 8439 + confronto completo del testo), `smalldata_test.cpp` (confronto a 3 vie contro OpenSSL reale), `BasicDigestSHA256/Blakes.cpp` (vettori FIPS/RFC corretti), `CryptoInfo.cpp` (listing corretto).

---

## Note collaterali

- `AESNI_bckp.cpp`, `AESNI_last_not_ok.cpp`, `x86CPUDigest_cr4.cpp`: file di tentativi abbandonati non compilati nel Jamfile, utili come riferimento storico ma contengono via via gli stessi bug mai risolti.
- `BInitPadLockCrypto()` resta commentato in `crypto_module.cpp` (riga 43) — PadLock AES non è raggiungibile a runtime. `BInitx86CPUDigest()` è stato invece **riattivato** dopo il fix verificato (vedi bug #1 sopra).

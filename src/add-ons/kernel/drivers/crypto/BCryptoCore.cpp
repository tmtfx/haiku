/*
 * Copyright 2026, Fabio Tomat <f.t.public@gmail.com>
 * All rights reserved. Distributed under the terms of the MIT license.
 */
#include "BCryptoCore.h"
#include <crypto/BCryptoDefs.h>
#include "BCryptoCPU.h"
#include <string.h>
#include <crypto/BCryptoKernelInternal.h>
#include "BCryptoDevice.h"
#include "SoftCryptoPriv.h" 

#include <lock.h>
#include <util/AutoLock.h>
#include <util/DoublyLinkedList.h>
#include <new>
#include <debug.h>
#include <malloc.h>

using BPrivate::AutoLocker;

bool bcrypto_save_regs(BCryptoFPUContext* ctx) {
	// Verifica di sicurezza: l'indirizzo DEVE essere allineato a 64 byte
	if (((uintptr_t)ctx & 63) != 0) {
        return false; 
    }
    // oppure così, ma è più lenta:
    //if (((uintptr_t)ctx % 64) != 0) {
    //    return false; 
    //}
    // questo nel caso dovessi aggiungere altri campi prima
    //if (((uintptr_t)ctx->state & 63) != 0) {
    //    return false; // O gestisci l'errore: XSAVE crasherebbe qui
    //}
    if (gXsaveSize > B_MAX_XSAVE_SIZE) {
        dprintf("BCRYPTO: La CPU richiede %u byte, ma il buffer è di soli %d!", 
              gXsaveSize, B_MAX_XSAVE_SIZE);
        return false;
    }

    if (gHasXsave) {
        // Usiamo l'assembly inline per invocare XSAVE
        // edx:eax contiene la maschera dei registri da salvare
        uint32 low = (uint32)gXsaveMask;
        uint32 high = (uint32)(gXsaveMask >> 32);

        // valutare se è meglio:
        //asm volatile (
        //    "xsave %[state]"
        //    : "=m" (ctx->state)  // Diciamo a GCC che scriviamo in memoria
        //    : [state] "m" (ctx->state), "a" (low), "d" (high)
        //    : "memory"
        //);
        
        //asm volatile (
        //    "xsave %[state]"
        //    : "=m" (*ctx) // Diciamo a GCC: "Guarda che scrivo nella memoria puntata da ctx"
        //    : [state] "m" (*ctx), "a" (low), "d" (high)
        //    : "memory"
        //);
        asm volatile (
            "xsave (%[ptr])"
            : : [ptr] "r" (ctx), "a" (low), "d" (high)
            : "memory"
        );
    } else {
        //asm volatile (
        //    "fxsave %[state]"
        //    : "=m" (ctx->state)
        //    : [state] "m" (ctx->state)
        //    : "memory"
        //);
        asm volatile (
            "fxsave (%[ptr])"
            : : [ptr] "r" (ctx)
            : "memory"
        );
    }
    return true;
}

void bcrypto_restore_regs(BCryptoFPUContext* ctx) {
    if (gHasXsave) {
        uint32 low = (uint32)gXsaveMask;
        uint32 high = (uint32)(gXsaveMask >> 32);
        
        asm volatile (
            "xrstor %[state]"
            : : [state] "m" (ctx->state), "a" (low), "d" (high)
            : "memory"
        );
    } else {
        asm volatile (
            "fxrstor %[state]"
            : : [state] "m" (ctx->state)
            : "memory"
        );
    }
}

struct MutexLocking {
    typedef mutex* Lockable;
    static inline status_t Lock(Lockable lock) { return mutex_lock(lock); }
    static inline void Unlock(Lockable lock) { mutex_unlock(lock); }
};

static mutex sCryptoLock;
static bool sCoreInitialized = false;

struct AlgoNode : DoublyLinkedListLinkImpl<AlgoNode> {
    BCryptoAlgorithm* algo;
};

static DoublyLinkedList<AlgoNode> sAlgorithms;
static uint32 sCryptoCapabilities = 0;

status_t
crypto_init_core()
{
    if (sCoreInitialized) return B_OK;
    
    mutex_init(&sCryptoLock, "crypto core lock");
    
    // 1. Inizializza il manager dei dispositivi
    status_t status = crypto_manager_init();
    if (status != B_OK) {
        mutex_destroy(&sCryptoLock);
        return status;
    }
    
    // 2. Rileva e registra la CPU nel Manager
    crypto_device_info cpuInfo;
    if (BGetCPUCryptoInfo(&cpuInfo) == B_OK) {
        status = register_crypto_device(&cpuInfo);
        if (status == B_OK) {
            sCryptoCapabilities = cpuInfo.hw_type; 
        }
    }

    sCoreInitialized = true;
    return B_OK;
}

void
crypto_uninit_core()
{
    if (!sCoreInitialized) return;
    
    // Svuota la lista degli algoritmi
    MutexLocker _(&sCryptoLock);
    while (AlgoNode* node = sAlgorithms.RemoveHead()) {
        delete node;
    }

    crypto_manager_uninit();
    mutex_destroy(&sCryptoLock);
    
    sCoreInitialized = false;
    sCryptoCapabilities = 0;
}

uint32
BGetStoredCryptoCapabilities()
{
    return sCryptoCapabilities;
}


// Cosa deve effettivamente saper fare il modulo scelto. _FindAlgorithm
// scartava finora i moduli che non implementavano l'operazione richiesta
// SENZA provare il prossimo in ordine di priorità: per (B_CRYPTO_AES, GCM)
// AES-NI ha priorità più alta di SoftCrypto ma implementa solo Process (non
// StreamInit/Update/Final), quindi lo streaming GCM falliva sempre con
// B_NOT_SUPPORTED anche se SoftCrypto lo avrebbe gestito correttamente.
enum BCryptoRequirement {
    B_CRYPTO_REQ_ANY = 0,  // comportamento storico: nessun controllo sui puntatori a funzione
    B_CRYPTO_REQ_PROCESS,
    B_CRYPTO_REQ_HASH,
    B_CRYPTO_REQ_STREAM
};

static bool
_NodeSupports(AlgoNode* node, BCryptoRequirement req)
{
    switch (req) {
        case B_CRYPTO_REQ_ANY:     return true;
        case B_CRYPTO_REQ_PROCESS: return node->algo->Process != NULL;
        case B_CRYPTO_REQ_HASH:    return node->algo->HashInit != NULL;
        case B_CRYPTO_REQ_STREAM:  return node->algo->StreamInit != NULL;
    }
    return false;
}

// Nome (sottostringa) del motore forzato per il debug/test, vuoto = nessun
// forzamento. Protetto da sCryptoLock come il resto dello stato del Core.
#define B_CRYPTO_ENGINE_NAME_MAX 32
static char sForcedEngineName[B_CRYPTO_ENGINE_NAME_MAX] = { 0 };

status_t
BSetForcedEngine(const char* nameSubstring)
{
    MutexLocker _(sCryptoLock);
    if (nameSubstring == NULL || nameSubstring[0] == '\0') {
        sForcedEngineName[0] = '\0';
        return B_OK;
    }
    strlcpy(sForcedEngineName, nameSubstring, sizeof(sForcedEngineName));
    return B_OK;
}

static AlgoNode*
_FindAlgorithm(BCryptoAlgorithmID id, BCryptoMode mode, BCryptoRequirement req = B_CRYPTO_REQ_ANY)
{
    bool forced = sForcedEngineName[0] != '\0';

    DoublyLinkedList<AlgoNode>::Iterator it = sAlgorithms.GetIterator();
    while (AlgoNode* node = it.Next()) {
        if (node->algo->algorithm != id)
            continue;
        if (mode != B_CRYPTO_MODE_ANY && (node->algo->mode & mode) == 0)
            continue;

        if (forced) {
            // Modalità "forza motore": consideriamo solo il nodo il cui nome
            // contiene la sottostringa richiesta. Se esiste ma non supporta
            // l'operazione, NON ripieghiamo su un altro modulo: è più utile,
            // per isolare bug, fallire esplicitamente piuttosto che mascherare
            // in silenzio "il motore forzato non va bene per questa richiesta".
            if (strstr(node->algo->name, sForcedEngineName) == NULL)
                continue;
            return _NodeSupports(node, req) ? node : NULL;
        }

        // Selezione normale: priorità decrescente (lista già ordinata), ma
        // saltiamo i nodi che non implementano l'entry-point richiesto invece
        // di arrenderci al primo match su (algorithm, mode).
        if (_NodeSupports(node, req))
            return node;
    }
    return NULL;
}

// Ritorna B_OK se l'algoritmo esiste, B_ENTRY_NOT_FOUND altrimenti
status_t
BCheckAlgorithmAvailability(BCryptoAlgorithmID id)
{
    MutexLocker _(sCryptoLock);
    
    DoublyLinkedList<AlgoNode>::Iterator it = sAlgorithms.GetIterator();
    while (AlgoNode* node = it.Next()) {
        if (node->algo->algorithm == id)
            return B_OK;
    }
    
    return B_ENTRY_NOT_FOUND;
}

// Riempie la struct info basandosi sul cookie (indice)
status_t
BGetAlgorithmInfo(BCryptoAlgorithmInfo* info)
{
    if (info == NULL)
        return B_BAD_VALUE;

    MutexLocker _(sCryptoLock);
    
    uint32 target = info->cookie;
    uint32 current = 0;

    DoublyLinkedList<AlgoNode>::Iterator it = sAlgorithms.GetIterator();
    while (AlgoNode* node = it.Next()) {
        if (current == target) {
            info->id = node->algo->algorithm;
            info->mode = node->algo->mode;
            info->flags = node->algo->flags;
            strlcpy(info->vendor, node->algo->name, sizeof(info->vendor));
            
            // Prepariamo il cookie per la chiamata successiva
            info->cookie = target + 1;
            return B_OK;
        }
        current++;
    }

    return B_ENTRY_NOT_FOUND;
}

/*   NOTE TODO
 * Il "Dangling Pointer" in BRegisterCryptoAlgorithm
 *
 * Nella tua funzione di registrazione, aggiungi un nodo alla lista 
 * ma non copi la struttura dell'algoritmo.
 *
 *     node->algo = algorithm; // ERRORE POTENZIALE
 *
 * Se il driver che registra l'algoritmo ha dichiarato BCryptoAlgorithm come 
 * variabile locale (sullo stack) o se il driver viene scaricato, node->algo 
 * punterà a memoria non valida. Soluzione: Dato che nel driver abbiamo usato 
 * static, per ora funziona, ma per un Core robusto sarebbe meglio fare una 
 * copia della struttura o assicurarsi che il driver resti in memoria.
 */
status_t
BRegisterCryptoAlgorithm(BCryptoAlgorithm* algorithm)
{
	if (!algorithm)
        return B_BAD_VALUE;
        
    MutexLocker _(sCryptoLock);

    AlgoNode* node = new(std::nothrow) AlgoNode;
    if (node == NULL)
        return B_NO_MEMORY;
        
    node->algo = algorithm;
    //append by priority
    DoublyLinkedList<AlgoNode>::Iterator it = sAlgorithms.GetIterator();
    AlgoNode* insertBefore = nullptr;

    while (AlgoNode* existing = it.Next()) {
        if (algorithm->priority > existing->algo->priority) {
            insertBefore = existing;
            break;
        }
    }
    
    if (insertBefore)
        sAlgorithms.InsertBefore(insertBefore, node);
    else
        sAlgorithms.Add(node); 

    return B_OK;
}

status_t
BUnregisterCryptoAlgorithm(BCryptoAlgorithmID algorithm)
{
	MutexLocker _(sCryptoLock);
	
	DoublyLinkedList<AlgoNode>::Iterator it = sAlgorithms.GetIterator();
	while (AlgoNode* node = it.Next()) {
		if (node->algo->algorithm == algorithm) {
			sAlgorithms.Remove(node);
			delete node;
			return B_OK;
		}
	}
	return B_ENTRY_NOT_FOUND;

}
// Funzione helper per gestire la callback in modo uniforme
static status_t _FinalizeRequest(BCryptoRequest* request, status_t st) {
    if (request->completionCallback) {
        request->completionCallback(request, st);
        return B_OK;
    }
    return st;
}

status_t
BHashInit(crypto_session* session)
{
    MutexLocker _(sCryptoLock);
    AlgoNode* node = _FindAlgorithm(session->algorithm, B_CRYPTO_MODE_ANY, B_CRYPTO_REQ_HASH);
    if (!node || !node->algo->HashInit) return B_NOT_SUPPORTED;

    status_t st = node->algo->HashInit(&session->algorithm_state, &session->state_size);
    if (st == B_OK) {
        // lock_memory() e' pensata per "fissare" pagine UTENTE in RAM
        // durante un'operazione del kernel (evitare che vadano in swap).
        // session->algorithm_state e' memoria del KERNEL (malloc/memalign nel
        // driver stesso): e' sempre residente per definizione, non le serve
        // alcun "lock". Chiamare lock_memory() su di essa puo' fallire con
        // B_PERMISSION_DENIED quando la pagina appena allocata non e' ancora
        // fisicamente mappata e serve un page-fault per mapparla (vedi
        // vm_soft_fault() in vm.cpp) -- confermato su hardware reale: TUTTI
        // gli algoritmi di digest (Software, Hybrid, SHA-NI) fallivano allo
        // stesso modo per questo motivo, indipendentemente dall'algoritmo.
        session->is_active = true;
    }
    return st;
}
status_t
BHashUpdate(crypto_session* session, BCryptoUserRequest* request)
{
    MutexLocker _(sCryptoLock);
    AlgoNode* node = _FindAlgorithm(session->algorithm, B_CRYPTO_MODE_ANY, B_CRYPTO_REQ_HASH);
    if (!node || !node->algo->HashUpdate) return B_NOT_SUPPORTED;
    
    // Lock della memoria sorgente (chunk attuale). NOTA SUL FLAG: in Haiku
    // lock_memory() interpreta B_READ_DEVICE come "serve accesso in
    // SCRITTURA" (vedi lock_memory_etc in vm.cpp: writable = flags &
    // B_READ_DEVICE), nome controintuitivo ma e' la semantica reale. Qui la
    // sorgente viene solo LETTA dal driver (dati in ingresso per l'hash):
    // usare B_READ_DEVICE richiedeva erroneamente anche il permesso di
    // scrittura, facendo fallire con B_PERMISSION_DENIED qualunque sorgente
    // genuinamente di sola lettura (es. una stringa letterale in .rodata) --
    // confermato su hardware reale. Flag 0 = richiede solo lettura.
    status_t st = B_OK;
    size_t lockedCount = 0;
    for (size_t i = 0; i < request->vectorCount; i++) {
        st = lock_memory(request->source[i].iov_base, request->source[i].iov_len, 0);
        if (st != B_OK) break;
        lockedCount++;
    }

    if (st == B_OK) {
    	/* O forzo la residenza in memoria del contesto FPU
    	 * o faccio lock_memory sul contesto in BHashInit */
        // FORZA la residenza della memoria del contesto FPU
        // Scriviamo uno zero (o leggiamo) nel primo e ultimo byte della struct
        // per assicurarci che il kernel carichi la pagina PRIMA di disabilitare gli interrupt.
        //volatile uint8* fpu_ptr = (volatile uint8*)&((SoftSHA256Context*)session->algorithm_state)->fpu_save;
        //fpu_ptr[0] = fpu_ptr[0]; 
        //fpu_ptr[sizeof(BCryptoFPUContext) - 1] = fpu_ptr[sizeof(BCryptoFPUContext) - 1];
        
        //volatile uint8* fpu_ptr = (volatile uint8*)session->algorithm_state;
        //size_t size = session->state_size;

        // Tocchiamo l'inizio di ogni pagina coinvolta nel contesto
        //for (size_t offset = 0; offset < size; offset += 4096) {
        //    fpu_ptr[offset] = fpu_ptr[offset];
        //}
        
        UserAccessExposer access;
        st = node->algo->HashUpdate(session->algorithm_state, request->source, request->vectorCount);
    }

    // Sblocchiamo subito (stesso flag usato per il lock)
    for (size_t i = 0; i < lockedCount; i++) {
        unlock_memory(request->source[i].iov_base, request->source[i].iov_len, 0);
    }

    return st;
}
status_t
BHashFinal(crypto_session* session, BCryptoUserRequest* request)
{
    // 1. Controllo base: se non c'è la sessione, non possiamo fare nulla.
    if (session == NULL)
        return B_BAD_VALUE;

    MutexLocker _(sCryptoLock);
    status_t st = B_OK;

    // 2. FASE DI CALCOLO (Solo se la sessione è attiva e abbiamo una richiesta)
    // Se request è NULL, saltiamo questa parte e andiamo dritti al CLEANUP.
    if (session->is_active && session->algorithm_state != NULL) {
        AlgoNode* node = _FindAlgorithm(session->algorithm, B_CRYPTO_MODE_ANY, B_CRYPTO_REQ_HASH);
        
        if (node && node->algo->HashFinal) {
            uint8 tempDigest[64]; // Buffer sicuro sullo stack
            st = node->algo->HashFinal(session->algorithm_state, tempDigest);

            // Copiamo il digest all'utente solo se ci è stata passata una richiesta valida
            if (st == B_OK && request != NULL && request->destination != NULL) {
                size_t hashLen = decode_hash_length(session->algorithm);
                
                // Protezione SMAP e Lock per la memoria utente
                if (lock_memory(request->destination[0].iov_base, hashLen, B_READ_DEVICE) == B_OK) {
                    UserAccessExposer access;
                    memcpy(request->destination[0].iov_base, tempDigest, hashLen);
                    unlock_memory(request->destination[0].iov_base, hashLen, B_READ_DEVICE);
                } else {
                    st = B_BAD_ADDRESS;
                }
            }
        } else {
            st = B_NOT_SUPPORTED;
        }
    }

    // --- 3. CLEANUP OBBLIGATORIO (Il cuore della stabilità) ---
    // Gestiamo la memoria allocata in BHashInit indipendentemente dall'esito del calcolo.
    
    if (session->algorithm_state != NULL) {
        // Pulizia dati sensibili
        bcrypto_secure_memzero(session->algorithm_state, session->state_size);

        // Restituzione allo Slab Allocator del Kernel
        free(session->algorithm_state);

        // Neutralizzazione dei puntatori per evitare Use-After-Free
        session->algorithm_state = NULL;
    }

    session->is_active = false;

    return st;
}
status_t
BStreamInit(crypto_session* session, BCryptoRequest* req)
{
	MutexLocker _(sCryptoLock);
    //BCryptoAlgorithm* algo = _FindAlgorithm(session->algorithm, session->mode);
    AlgoNode* node = _FindAlgorithm(session->algorithm, session->mode, B_CRYPTO_REQ_STREAM);
    //if (!node || !node->algo->StreamInit) return B_NOT_SUPPORTED;
    if (!node) return B_NOT_SUPPORTED;
    if (node->algo->StreamInit == nullptr) {
        dprintf("CryptoCore: Errore - l'algoritmo %d non supporta lo streaming!\n", session->algorithm);
        return B_NOT_SUPPORTED;
    }

    void* context = nullptr;
    size_t actualSize = 0;

    // Se c'è AAD, blocchiamone la memoria utente prima di esporla con STAC/CLAC
    // (stessa convenzione usata per GCM one-shot in BSubmitCryptoRequest).
    bool aadLocked = false;
    if (req->aad != nullptr && req->aadLength > 0) {
        // AAD e' solo LETTA dal driver (mai scritta): flag 0, non
        // B_READ_DEVICE (che in Haiku richiede il permesso di SCRITTURA,
        // vedi nota in BHashUpdate).
        status_t lockStatus = lock_memory((void*)req->aad, req->aadLength, 0);
        if (lockStatus != B_OK) return lockStatus;
        aadLocked = true;
    }

    // Chiamiamo l'inizializzazione dell'algoritmo
    // StreamInit allocherà la struct corretta (SoftAESContext o AESNIContext)
    //status_t status = node->algo->StreamInit(&context, &actualSize, (const uint8*)req->key, req->keyLength, (const uint8*)req->iv, req->ivLength);
    // 1. Abilitiamo l'accesso alla memoria utente per leggere Key e IV
    status_t status;
    {
        UserAccessExposer access;
        status = node->algo->StreamInit(&context, &actualSize,
            req->operation,
            (const uint8*)req->key, req->keyLength,
            (const uint8*)req->iv, req->ivLength,
            req->aad, req->aadLength);
    }

    if (aadLocked)
        unlock_memory((void*)req->aad, req->aadLength, 0);

    if (status != B_OK) return status;

    // context e' memoria del KERNEL (allocata dal modulo in StreamInit), non
    // memoria utente: non serve lock_memory() (vedi nota in BHashInit sopra).
    session->algorithm_state = context;
    session->state_size = actualSize;
    session->is_active = true;
    return B_OK;
}
status_t
BStreamUpdate(crypto_session* session, BCryptoRequest* req)
{
	MutexLocker _(sCryptoLock);
    //BCryptoAlgorithm* algo = _FindAlgorithm(session->algorithm, session->mode);
    AlgoNode* node = _FindAlgorithm(session->algorithm, session->mode, B_CRYPTO_REQ_STREAM);
    if (!node || !node->algo->StreamUpdate) return B_NOT_SUPPORTED;
    
    status_t st = B_OK;
    size_t lockedSrcCount = 0;
    size_t lockedDstCount = 0;

    // 1. Blocco memoria SORGENTE (il driver la legge soltanto: flag 0, non
    // B_READ_DEVICE che in Haiku richiede il permesso di SCRITTURA).
    for (size_t i = 0; i < req->vectorCount; i++) {
        st = lock_memory(req->source[i].iov_base, req->source[i].iov_len, 0);
        if (st != B_OK) break;
        lockedSrcCount++;
    }
    // 2. Blocco memoria DESTINAZIONE (il driver ci scrive il risultato:
    // serve B_READ_DEVICE, che in Haiku e' il flag che richiede scrittura
    // nonostante il nome controintuitivo -- era invertito con la sorgente).
    if (st == B_OK) {
        for (size_t i = 0; i < req->vectorCount; i++) {
            st = lock_memory(req->destination[i].iov_base, req->destination[i].iov_len, B_READ_DEVICE);
            if (st != B_OK) break;
            lockedDstCount++;
        }
    }
    
    if (st == B_OK) {
        UserAccessExposer access; // Disabilita SMAP tramite AC flag
        st = node->algo->StreamUpdate(session->algorithm_state, 
                                      req->source, 
                                      req->destination, 
                                      req->vectorCount);
    }

    // 4. Cleanup (Unlock) in ordine inverso o speculare (stessi flag del lock)
    for (size_t i = 0; i < lockedDstCount; i++) {
        unlock_memory(req->destination[i].iov_base, req->destination[i].iov_len, B_READ_DEVICE);
    }
    for (size_t i = 0; i < lockedSrcCount; i++) {
        unlock_memory(req->source[i].iov_base, req->source[i].iov_len, 0);
    }

    return st;

    // Passiamo il contesto salvato nella sessione
    //return node->algo->StreamUpdate(session->algorithm_state, req->source, req->destination, req->vectorCount); fa SMAP
    //return node->algo->StreamUpdate(session->algorithm_state, (const iovec*)req->source, (const iovec*)req->destination, req->vectorCount); se da problemi di cast, fa SMAP
}
status_t
BStreamFinal(crypto_session* session, BCryptoRequest* req)
{
	MutexLocker _(sCryptoLock);
    AlgoNode* node = _FindAlgorithm(session->algorithm, session->mode, B_CRYPTO_REQ_STREAM);
    if (!node || !node->algo->StreamFinal) return B_NOT_SUPPORTED;
    
    if (session->algorithm_state == nullptr) return B_BAD_VALUE;

    uint8 tag[16];
    status_t status = node->algo->StreamFinal(session->algorithm_state, tag);

    if (status == B_OK && req != nullptr && req->destination != nullptr) {
        // Copiamo il tag generato nel buffer di destinazione dell'utente
        // Usiamo memcpy sicura perché req->destination è già stato validato nell'ioctl
        //memcpy((uint8*)req->destination[0].iov_base, tag, 16); SMAP/page fault
        // Destinazione: il driver ci SCRIVE il tag, serve B_READ_DEVICE
        // (il flag che in Haiku richiede scrittura, non il nome che suggerisce).
        status_t lockStatus = lock_memory(req->destination[0].iov_base, 16, B_READ_DEVICE);

        if (lockStatus == B_OK) {
            // 2. Apriamo la porta SMAP per la copia
            UserAccessExposer access;
            memcpy((uint8*)req->destination[0].iov_base, tag, 16);

            unlock_memory(req->destination[0].iov_base, 16, B_READ_DEVICE);
        } else {
            status = lockStatus;
        }
    }
    /* NON QuI in UNINIT
    if (session->algorithm_state != nullptr && session->state_size > 0) {
        bcrypto_secure_memzero(session->algorithm_state, session->state_size);
        unlock_memory(session->algorithm_state, session->state_size, B_READ_DEVICE);
        
        // Fondamentale: settiamo state_size a 0 per dire alla BStreamUninit 
        // che la memoria fisica è già stata sbloccata.
        session->state_size = 0;
    }*/

    // Pulizia di sicurezza
    //bcrypto_secure_memzero(session->algorithm_state, session->state_size);
    //secure_memzero(session->algorithm_state, get_context_size(session->algorithm));
    //unlock_memory(session->algorithm_state, session->state_size, B_READ_DEVICE);
    //free(session->algorithm_state);

    //session->algorithm_state = nullptr;
    //session->state_size = 0;
    //session->is_active = false;
    
    return status;
}
// LIBERA LA MEMORIA E BASTA
status_t
BStreamUninit(crypto_session* session) {
    if (session == NULL || session->algorithm_state == NULL)
        return B_OK;

    if (session->state_size > 0) {
        bcrypto_secure_memzero(session->algorithm_state, session->state_size);
        // Niente unlock_memory(): session->algorithm_state e' memoria del
        // kernel (vedi nota in BHashInit), non era mai stata "lockata" per
        // davvero in modo significativo in BStreamInit dopo il fix sopra.
    }

    {
        MutexLocker _(sCryptoLock);
        AlgoNode* node = _FindAlgorithm(session->algorithm, session->mode, B_CRYPTO_REQ_STREAM);
        if (node != NULL && node->algo->StreamUninit != NULL) {
            // Il modulo conosce il proprio layout interno e libera le
            // sotto-allocazioni (es. cipher_ctx/auth_ctx) prima che liberiamo
            // il contenitore esterno qui sotto.
            node->algo->StreamUninit(session->algorithm_state);
        } else {
            // Nessun modulo risolvibile (es. smontato nel frattempo) o modulo
            // senza StreamUninit dedicato: NON indoviniamo il layout interno.
            // Meglio perdere le sotto-allocazioni (leak) che chiamare free()
            // su un puntatore letto da una struct che potrebbe non essere
            // affatto un SoftAEADContext.
            dprintf("BCRYPTO: BStreamUninit senza modulo/StreamUninit per l'algoritmo %d, libero solo il contenitore esterno\n",
                session->algorithm);
        }
    }
    free(session->algorithm_state);

    session->algorithm_state = NULL;
    session->state_size = 0;
    session->is_active = false;
    return B_OK;
}
status_t
BSubmitCryptoRequest(BCryptoRequest* request)
{
    if (!request) {
        return B_BAD_VALUE;
    }

    MutexLocker _(sCryptoLock);

    AlgoNode* node = _FindAlgorithm(request->algorithm, request->mode, B_CRYPTO_REQ_PROCESS);
    if (!node)
        return B_NOT_SUPPORTED;
    
    BCryptoAlgorithm* algo = node->algo;
    
        // --- SCENARIO 1: Driver con supporto Asincrono Reale (Schede PCIe) ---
        // Se l'algoritmo ha un flag che indica "Gestisco io la memoria/DMA"
    if (algo->flags & B_CRYPTO_ALG_ASYNC) {
        status_t st = algo->Process(request);
            
        if (st == B_PENDING) {
            // Il driver ha preso in carico tutto. 
            // Il Core non tocca i buffer e non chiama la callback.
            return B_OK; 
        }
        // Se ritorna B_OK o errore, proseguiamo alla gestione callback
        return _FinalizeRequest(request, st);
    }
    
    if (request->operation == B_CRYPTO_DIGEST) {
    	/*  HARD WAY */
        status_t st = B_OK;
        size_t lockedSrcCount = 0;

        // Il lock della destinazione è condizionale (saltato quando
        // source[i] e destination[i] coincidono, vedi sotto), quindi un
        // semplice contatore non basta a ricostruire *quali* indici sono
        // stati davvero lockati -- se un vettore in mezzo ha lo stesso
        // buffer e un altro no, lo sblocco finale finiva per sbloccare
        // l'indice sbagliato (stesso tipo di bug già trovato e corretto
        // nel ramo GCM qui sotto, vedi quel commento).
        bool* lockedDst = new(std::nothrow) bool[request->vectorCount]();
        if (lockedDst == NULL)
            return B_NO_MEMORY;

        // Lock sorgenti
        // 1. LOCK: Proteggiamo i buffer
        for (size_t i = 0; i < request->vectorCount; i++) {
            // Sorgente: solo lettura -> flag 0 (vedi nota in BHashUpdate).
            st = lock_memory(request->source[i].iov_base, request->source[i].iov_len, 0);
            if (st != B_OK) break;
            lockedSrcCount++;

            if (request->source[i].iov_base != request->destination[i].iov_base) {
                // Destinazione: il driver ci scrive -> serve B_READ_DEVICE.
                st = lock_memory(request->destination[i].iov_base, request->destination[i].iov_len, B_READ_DEVICE);
                if (st != B_OK) break;
                lockedDst[i] = true;
            }
        }

        // 2. ESECUZIONE: Chiamiamo il driver ORA che la memoria è al sicuro
        if (st == B_OK) {
            UserAccessExposer access;
            st = algo->Process(request);
        }

        for (size_t i = 0; i < lockedSrcCount; i++)
             unlock_memory(request->source[i].iov_base, request->source[i].iov_len, 0);
        for (size_t i = 0; i < request->vectorCount; i++) {
            if (lockedDst[i])
                unlock_memory(request->destination[i].iov_base, request->destination[i].iov_len, B_READ_DEVICE);
        }
        delete[] lockedDst;

        return _FinalizeRequest(request, st);
        /* DEBUG WAY 
        status_t st = B_OK;
        size_t hashLen = decode_hash_length(request->algorithm);
    
        // 1. Alloca buffer kernel per l'input (supponendo vectorCount 1 per il test)
        // Se hai più vettori, dovresti sommare le lunghezze e concatenarli.
        void* kSrc = malloc(request->source[0].iov_len);
        if (kSrc == NULL) return B_NO_MEMORY;

        // 2. Alloca buffer kernel per il digest di output
        uint8 kDest[64]; // Massimo per SHA512/BLAKE2b

        // 3. Copia i dati dall'utente al kernel (gestisce SMAP in sicurezza)
        if (user_memcpy(kSrc, request->source[0].iov_base, request->source[0].iov_len) != B_OK) {
            free(kSrc);
            return B_BAD_ADDRESS;
        }

        // 4. Prepara la richiesta "Kernel-to-Kernel"
        iovec kSrcVec = { kSrc, request->source[0].iov_len };
        iovec kDestVec = { kDest, hashLen };
    
        BCryptoRequest kReq = *request;
        kReq.source = &kSrcVec;
        kReq.destination = &kDestVec;
        kReq.vectorCount = 1;

        // 5. Esegui il driver (niente UserAccessExposer qui, è memoria kernel!)
        st = algo->Process(&kReq);

        // 6. Se è andata bene, riporta il digest all'utente
        if (st == B_OK) {
            if (user_memcpy(request->destination[0].iov_base, kDest, hashLen) != B_OK)
                st = B_BAD_ADDRESS;
        }

        free(kSrc);
        return _FinalizeRequest(request, st);*/
    } else {
        status_t st = B_OK;
        if (request->mode == B_CRYPTO_MODE_GCM) {
            // --- GESTIONE COALESCING (Se troppi vettori o frammentazione eccessiva) ---
            // NB: i vettori solitamente non superano qualche megabyte totali per singola chiamata ioctl
            //     pertanto questa pratica è per lo più pratica e sicura tuttavia, se avessimo gigabyte
            //     di dati, malloc nel kernel potrebbe fallire o frammentare la memoria!
            // GCM deve essere processato in un colpo solo
            
            if (request->vectorCount > 32) {
                dprintf("using BounceBuffer");
                //size_t totalLen = 0;
                //for (size_t i = 0; i < request->vectorCount; i++) totalLen += request->source[i].iov_len;
                size_t dataLen = 0;
                for (size_t i = 0; i < request->vectorCount - 1; i++) 
                    dataLen += request->source[i].iov_len;
    
                size_t tagLen = request->source[request->vectorCount - 1].iov_len; // Dovrebbe essere 16
                
                // 2. Allocazione (Dati + Tag)
                void* bounceData = malloc(dataLen);
                void* bounceTag = malloc(tagLen);
                if (!bounceData || !bounceTag) {
                    free(bounceData); free(bounceTag);
                    return B_NO_MEMORY;
                }
                
                
                // 1. Allochiamo spazio anche per l'AAD se presente
                void* aadBuffer = NULL;
                if (request->aad && request->aadLength > 0) {
                    aadBuffer = malloc(request->aadLength);
                    if (!aadBuffer) {
                        free(bounceData);
                        free(bounceTag);
                        return B_NO_MEMORY;
                    }
        
                    // Copiamo l'AAD dallo spazio utente al kernel
                    if (user_memcpy(aadBuffer, request->aad, request->aadLength) != B_OK) {
                        free(bounceData);
                        free(bounceTag);
                        free(aadBuffer);
                        return B_BAD_ADDRESS;
                    }
                }
                
              
                size_t offset = 0;
                for (size_t i = 0; i < request->vectorCount - 1; i++) {
                    if (user_memcpy((uint8*)bounceData + offset, request->source[i].iov_base, request->source[i].iov_len) != B_OK) {
                        free(bounceData);
                        free(bounceTag);
                        free(aadBuffer);
                        return B_BAD_ADDRESS;
                    }
                    offset += request->source[i].iov_len;
                }
                
                if (user_memcpy(bounceTag, request->source[request->vectorCount - 1].iov_base, tagLen) != B_OK){
                    free(bounceData); free(bounceTag); free(aadBuffer);
                    return B_BAD_ADDRESS;
                }
                
                iovec kVecs[2] = {
                    { bounceData, dataLen }, // Vettore 0: DATI
                    { bounceTag,  tagLen  }  // Vettore 1: TAG
                };
            
                // Prepariamo richiesta singola per il driver
                BCryptoRequest kReq = *request;
                kReq.source = kVecs;
                kReq.destination = kVecs;
                kReq.vectorCount = 2;
                kReq.aad = (uint8*)aadBuffer;
                kReq.aadLength = request->aadLength;

                {
                    UserAccessExposer access;
                    st = algo->Process(&kReq);
                }

                // Unpack dei dati (solo se operazione riuscita)
                if (st == B_OK) {
                    // Copia i DATI (vettori 0 a N-1)
                    offset = 0;
                    for (size_t i = 0; i < request->vectorCount - 1; i++) {
                        user_memcpy(request->destination[i].iov_base, (uint8*)bounceData + offset, request->destination[i].iov_len);
                        offset += request->destination[i].iov_len;
                    }
                    // Copia il TAG (ultimo vettore)
                    if (request->operation == B_CRYPTO_ENCRYPT) {
                        user_memcpy(request->destination[request->vectorCount - 1].iov_base, bounceTag, tagLen);
                    }
                }
                free(bounceData);
                free(bounceTag);
                free(aadBuffer);
                return _FinalizeRequest(request, st);
            } // ---------- end coalescing case ------------
            
            // 1. Lock memory per TUTTI i vettori (Dati + Tag)
            // --- GESTIONE ZERO-COPY CON ROLLBACK SICURO ---
            bool aadLocked = false;
    
            // 1. Blocca l'AAD se presente (solo lettura -> flag 0)
            if (request->aad != NULL && request->aadLength > 0) {
                st = lock_memory((void*)request->aad, request->aadLength, 0);
                if (st != B_OK) return st;
                aadLocked = true;
            }

            size_t lockedCount = 0;
            bool lockedSrc[32] = { false };
            bool lockedDest[32] = { false };
            for (size_t i = 0; i < request->vectorCount; i++) {
                // BCrypto::Encrypt per GCM one-shot usa LO STESSO puntatore
                // per source[last] e destination[last] (il vettore del tag:
                // srcVecs[1]={outTag,16}, dstVecs[1]={outTag,16} in
                // BCrypto.cpp) -- a differenza di Decrypt, che usa un
                // dummyTag separato. Il vecchio codice, in quel caso, non
                // lockava MAI la destinazione in scrittura (la condizione
                // "source != destination" è falsa), lasciando il solo lock
                // in sola lettura della sorgente -- ma aesni_process_gcm ci
                // scrive davvero il tag in cifratura, causando un
                // "PANIC: SMAP violation" dentro la UserAccessExposer più
                // sotto (scrittura su una pagina utente bloccata solo per
                // lettura). Se l'indirizzo è lo stesso, basta un UNICO lock
                // con il flag di scrittura (che copre anche la lettura).
                bool sameBuffer = request->source[i].iov_base == request->destination[i].iov_base
                    && request->destination[i].iov_base != NULL;

                if (sameBuffer) {
                    st = lock_memory(request->destination[i].iov_base, request->destination[i].iov_len, B_READ_DEVICE);
                    if (st != B_OK) goto rollback;
                    lockedDest[i] = true;
                    lockedCount = i + 1;
                } else {
                    // Sorgente: solo lettura -> flag 0.
                    st = lock_memory(request->source[i].iov_base, request->source[i].iov_len, 0);
                    if (st != B_OK) goto rollback;
                    lockedSrc[i] = true;
                    lockedCount = i + 1; // Segnamo che questo indice source è lockato

                    if (request->destination[i].iov_base != NULL) {
                        st = lock_memory(request->destination[i].iov_base, request->destination[i].iov_len, B_READ_DEVICE);
                        if (st != B_OK) goto rollback;
                        lockedDest[i] = true;
                    }
                }
            }

            // 2. Chiamata diretta al driver con l'intera catena di iovec
            {
                UserAccessExposer access;
                st = algo->Process(request); // Il driver GCM gestirà vectorCount internamente
            }
rollback:
            for (size_t i = 0; i < lockedCount; i++) {
                if (lockedSrc[i]) {
                    unlock_memory(request->source[i].iov_base, request->source[i].iov_len, 0);
                }
                if (lockedDest[i]) {
                    unlock_memory(request->destination[i].iov_base, request->destination[i].iov_len, B_READ_DEVICE);
                }
            }
            if (aadLocked) {
                unlock_memory((void*)request->aad, request->aadLength, 0);
            }

            if (st != B_OK) return st;
            return _FinalizeRequest(request, st);
        } else {
            for (size_t i = 0; i < request->vectorCount; i++) {
                const iovec& srcOrig = request->source[i];
                iovec& dstOrig       = request->destination[i];
                size_t len = srcOrig.iov_len;

                if (len == 0) continue;
    
                // 1. Blocchiamo e mappiamo la memoria dell'utente. Sorgente:
                // solo lettura -> flag 0 (vedi nota in BHashUpdate sopra sul
                // significato reale, controintuitivo, di B_READ_DEVICE).
                st = lock_memory(srcOrig.iov_base, len, 0);
                if (st != B_OK) return st;

                // Se sorgente e destinazione sono diverse, blocchiamo anche la
                // destinazione: il driver ci scrive -> serve B_READ_DEVICE.
                bool separateDest = (srcOrig.iov_base != dstOrig.iov_base);
                if (separateDest) {
                    st = lock_memory(dstOrig.iov_base, len, B_READ_DEVICE);
                    if (st != B_OK) {
                        unlock_memory(srcOrig.iov_base, len, 0);
                        return st;
                    }
                }
                //__asm__ __volatile__ ("stac" : : : "cc");//user_access_enable();
                {
                    UserAccessExposer access;
                    // 2. Prepariamo una richiesta locale "Direct"
                    // AES-NI può lavorare direttamente sull'indirizzo utente se siamo nel contesto del thread chiamante
                    BCryptoRequest localReq = *request;
                    //localReq.source = const_cast<iovec*>(&srcOrig);
                    //localReq.destination = &dstOrig;
                    localReq.source = &request->source[i];
                    localReq.destination = &request->destination[i];
                    localReq.vectorCount = 1;
    
                    // 3. ESECUZIONE DEL DRIVER (AES-NI)
                    // Ora il driver riceve puntatori che puntano alla RAM fisica dell'utente
                    st = algo->Process(&localReq);
                }
                //__asm__ __volatile__ ("clac" : : : "cc");//user_access_disable();
                // 4. Sblocchiamo la memoria (stessi flag usati per il lock)
                unlock_memory(srcOrig.iov_base, len, 0);
                if (separateDest) {
                    unlock_memory(dstOrig.iov_base, len, B_READ_DEVICE);
                }
        
                if (st != B_OK) break;
            }
        }
        return _FinalizeRequest(request, st);
    }
    return B_NOT_SUPPORTED;
}

status_t
BFillBufferWithRandom(void* buffer, size_t length)
{
    // Invece di chiamare direttamente RDRAND, cerchiamo il miglior RNG registrato
    BCryptoRequest req{};
    iovec vec = { buffer, length };
    
    req.operation = B_CRYPTO_RANDOM; // O una costante B_CRYPTO_GENERATE
    req.algorithm = B_CRYPTO_RNG;
    req.destination = &vec;
    req.source = req.destination;
    req.vectorCount = 1;
    req.flags = B_CRYPTO_ALG_HW_ACCEL | B_CRYPTO_ALG_KERNEL_SPACE ; // Vogliamo solo hardware!
    
    // Passiamo per la logica ufficiale, così se c'è PadLock o RDRAND, 
    // il Core sceglie quello a priorità maggiore.
    return BSubmitCryptoRequest(&req);
}


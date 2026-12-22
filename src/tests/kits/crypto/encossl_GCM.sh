# Crea il file di testo originale (stesso contenuto del tuo codice)
echo -n "Haiku OS Streaming Crypto Test - Questo è un messaggio molto lungo per testare i chunk da 64KB..." > test_openssl.txt

# Cifra con OpenSSL
# -K: chiave (32 byte hex)
# -iv: IV (12 byte hex)
openssl enc -aes-256-gcm -K 0102030405060708091011121314151617181920212223242526272829303132 \
-iv aabbccddeeff001122334455 -in test_openssl.txt -out test_openssl.enc -verbose
# Prima qui c'era "-in test_data.txt": un file DIVERSO da quello appena
# scritto sopra (test_openssl.txt). Il confronto con l'output di
# CryptoTool-AESGCM.cpp "funzionava" solo perché test_data.txt, generato da
# un run precedente di quel tool, aveva per puro caso lo stesso contenuto;
# cambiando il messaggio in uno dei due posti il confronto si sarebbe rotto
# senza che lo script se ne accorgesse.

# CI inputs

`default.xex.enc` is the game executable the recompilation pipeline needs,
encrypted with AES-256 (PBKDF2). The passphrase lives only in this
repository's Actions secrets; the workflows decrypt it at build time so no
game material is ever stored in the clear. Bring your own copy of the game
to play the port — the APK contains no game data.

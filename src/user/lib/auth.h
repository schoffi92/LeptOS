#pragma once

/*
 * auth_check: does `password` match `user`'s entry in /etc/shadow?
 *
 * Returns 1 on a match, 0 otherwise -- including an unknown user and a locked
 * ("!") or damaged entry, which match nothing. The stored form is
 * "pbkdf2-sha256$iterations$salt$hash"; the password is run through PBKDF2 with
 * the stored salt and iteration count and compared to the stored hash. Both the
 * file (which holds the hashes) and the derived key are wiped before returning.
 */
int auth_check(const char *user, const char *password);

/*
 * auth_has_password: can `user` log in with a password at all? 1 if their
 * /etc/shadow entry is a real hash, 0 if it is locked ("!"), empty, damaged,
 * or the user is unknown. The greeter uses it to leave locked accounts off the
 * login screen. It does not read any password and tells nothing about what the
 * password is.
 */
int auth_has_password(const char *user);

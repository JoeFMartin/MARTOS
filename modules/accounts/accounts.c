// The accounts module (spec section 2, "Account" and "Entering an account"). It
// serves the system account's ACCOUNTS file, which has a record for each account;
// field 1 is the account's password, scrambled so that it cannot be turned back, or
// nothing if the account has none. It is the one place a password is checked.
#include "declared.h"

static const struct text storage = {(const uint8_t *)"STORAGE", 7};
static const struct text system_account = {(const uint8_t *)"SYSTEM", 6};

static uint8_t ask_bytes[1 << 16];
static struct builder ask = {.bytes = ask_bytes, .capacity = sizeof ask_bytes};

// SHA-256, the standard one-way function, as its standard defines it.
static uint32_t turn(uint32_t value, int by) { return value >> by | value << (32 - by); }

static void sha256(struct text message, uint8_t digest[32]) {
    static const uint32_t constants[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
        0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
        0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
        0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
        0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
        0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
        0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
        0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2};
    uint32_t state[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                         0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    // The message is followed by a one bit, zeroes, and its length in bits, to a whole
    // number of 64-byte blocks.
    uint64_t padded = (message.length + 9 + 63) / 64 * 64;
    for (uint64_t start = 0; start < padded; start += 64) {
        uint32_t words[64];
        uint32_t now[8];
        for (uint64_t at = 0; at < 64; at++) {
            uint64_t place = start + at;
            uint8_t byte = place < message.length    ? message.bytes[place]
                           : place == message.length ? 0x80
                           : place >= padded - 8
                               ? (uint8_t)(message.length * 8 >> 8 * (padded - 1 - place))
                               : 0;
            words[at / 4] = at % 4 == 0 ? byte : words[at / 4] << 8 | byte;
        }
        for (int at = 16; at < 64; at++) {
            uint32_t early = words[at - 15];
            uint32_t late = words[at - 2];
            words[at] = words[at - 16] + (turn(early, 7) ^ turn(early, 18) ^ early >> 3) +
                        words[at - 7] + (turn(late, 17) ^ turn(late, 19) ^ late >> 10);
        }
        memcpy(now, state, sizeof now);
        for (int at = 0; at < 64; at++) {
            uint32_t first = now[7] + (turn(now[4], 6) ^ turn(now[4], 11) ^ turn(now[4], 25)) +
                             ((now[4] & now[5]) ^ (~now[4] & now[6])) + constants[at] + words[at];
            uint32_t second = (turn(now[0], 2) ^ turn(now[0], 13) ^ turn(now[0], 22)) +
                              ((now[0] & now[1]) ^ (now[0] & now[2]) ^ (now[1] & now[2]));
            for (int place = 7; place > 0; place--) {
                now[place] = now[place - 1];
            }
            now[4] += first;
            now[0] = first + second;
        }
        for (int place = 0; place < 8; place++) {
            state[place] += now[place];
        }
    }
    for (int at = 0; at < 32; at++) {
        digest[at] = (uint8_t)(state[at / 4] >> 8 * (3 - at % 4));
    }
}

// Scrambles a password for an account, as 64 hexadecimal digits. The account's name
// goes in too, so that the same password scrambles differently for each account, and
// the function is applied many times over, so that guessing is slow.
static struct text scramble(struct text account, struct text password) {
    static uint8_t digits[64];
    uint8_t bytes[512];
    uint8_t digest[32];
    struct builder mixed = {.bytes = bytes, .capacity = sizeof bytes};
    build_record(&mixed, account);
    build_field(&mixed, password);
    sha256((struct text){bytes + 4, mixed.length - 4}, digest);
    for (int round = 0; round < 5000; round++) {
        sha256((struct text){digest, sizeof digest}, digest);
    }
    for (uint64_t at = 0; at < sizeof digits; at++) {
        digits[at] = (uint8_t)"0123456789abcdef"[digest[at / 2] >> (at % 2 == 0 ? 4 : 0) & 15];
    }
    return (struct text){digits, sizeof digits};
}

// Asks the storage engine about the ACCOUNTS file, with this module's own rights.
// Returns whether it worked, leaving the reply's records in answer.
static bool send(struct text *answer) {
    struct text why = {};
    *answer = module_call_own(storage, built(&ask));
    return !ask.full && !reply_failed(answer, &why);
}

static void begin(struct text operation) {
    ask.length = 0;
    ask.full = false;
    build_record(&ask, operation);
    build_field(&ask, TEXT("ACCOUNTS"));
}

// Words are kept in capitals, and an account's name is a word.
static struct text capitals(struct text name) {
    static uint8_t bytes[32];
    name.length = name.length < sizeof bytes ? name.length : sizeof bytes;
    for (uint64_t at = 0; at < name.length; at++) {
        bytes[at] =
            name.bytes[at] >= 'a' && name.bytes[at] <= 'z' ? name.bytes[at] - 32 : name.bytes[at];
    }
    return (struct text){bytes, name.length};
}

// ENTER: the terminal's request when ENTER is typed at its input line, or the
// desktop's when an account is named in its bar; from any other module it is refused.
// Field 1 is the account and field 2 the password typed, if one has been asked for.
// The reply's first record is ASK if a password is needed.
void do_enter(const struct request *request, struct builder *reply) {
    static uint8_t kept[128];
    struct text account = capitals(record_part(request->record, 1, 0, 0));
    struct text password = record_part(request->record, 2, 0, 0);
    struct text answer = {};
    struct text record = {};
    struct text why = {};
    if (!text_same(request->module, TEXT("TERMINAL")) &&
        !text_same(request->module, TEXT("DESKTOP"))) {
        reply_error(reply, TEXT("An account is entered only at the terminal's input line, or "
                                "in the desktop's bar."));
        return;
    }
    begin(TEXT("READ"));
    build_field(&ask, account);
    if (!send(&answer) || !set_next(&answer, &record)) {
        reply_error(reply, TEXT("There is no account of that name."));
        return;
    }
    struct text scrambled = record_part(record, 1, 0, 0);
    scrambled.length = scrambled.length < sizeof kept ? scrambled.length : sizeof kept;
    memcpy(kept, scrambled.bytes, scrambled.length);
    scrambled.bytes = kept;
    if (scrambled.length > 0 && password.length == 0) {
        build_record(reply, TEXT("ASK"));
        build_field(reply, TEXT("Password?"));
        return;
    }
    if (scrambled.length > 0 && !text_same(scramble(account, password), scrambled)) {
        event(event_refused, account);
        reply_error(reply, TEXT("That is not the password."));
        return;
    }
    // The manager has the core move the terminal, or the desktop, to the account.
    ask.length = 0;
    build_record(&ask, TEXT("ACT"));
    build_field(&ask, request->module);
    build_field(&ask, account);
    answer = module_call(TEXT("MANAGER"), built(&ask));
    if (reply_failed(&answer, &why)) {
        reply_error(reply, why);
        return;
    }
    event(event_entered, account);
    build_record(reply, TEXT("OK"));
    build_field(reply, account);
}

// WHO: replies with the account the request is made for, in field 1.
void do_who(const struct request *request, struct builder *reply) {
    build_record(reply, TEXT("OK"));
    build_field(reply, request->account);
}

// Carries out READ or SCAN. A password is never given out, even scrambled: the
// reply says only whether there is one.
static void show(const struct request *request, struct builder *reply) {
    struct text record = {};
    begin(record_part(request->record, 0, 0, 0));
    build_field(&ask, record_part(request->record, 2, 0, 0));
    struct text all = module_call_own(storage, built(&ask));
    if (!set_next(&all, &record) || !text_same(record_part(record, 0, 0, 0), TEXT("OK"))) {
        reply_error(reply, TEXT("The accounts cannot be read just now."));
        return;
    }
    build_record(reply, record);
    while (set_next(&all, &record)) {
        bool has_password = record_part(record, 1, 0, 0).length > 0;
        build_record(reply, (struct text){});
        build_changed(reply, record, 1, 0, 0, has_password ? TEXT("SET") : (struct text){});
    }
}

void do_read(const struct request *request, struct builder *reply) { show(request, reply); }

void do_scan(const struct request *request, struct builder *reply) { show(request, reply); }

// WRITE: makes an account, or sets an account's password, which is field 1 as typed.
// The system account may do either for any account; any other account may only set
// its own password. A new account is given its vocabulary file.
void do_write(const struct request *request, struct builder *reply) {
    static uint8_t write_bytes[1 << 16];
    struct builder write = {.bytes = write_bytes, .capacity = sizeof write_bytes};
    struct text records = request->records;
    struct text record = {};
    struct text answer = {};
    struct text found = {};
    bool system = text_same(request->account, system_account);
    build_record(&write, TEXT("WRITE"));
    build_field(&write, TEXT("ACCOUNTS"));
    while (set_next(&records, &record)) {
        struct text account = capitals(record_part(record, 0, 0, 0));
        struct text password = record_part(record, 1, 0, 0);
        begin(TEXT("READ"));
        build_field(&ask, account);
        bool exists = send(&answer) && set_next(&answer, &found);
        if (!system && (!exists || !text_same(account, request->account))) {
            reply_error(reply,
                        TEXT("Only the system account can make an account or change another's."));
            return;
        }
        if (!exists) {
            ask.length = 0;
            build_record(&ask, TEXT("CREATE"));
            build_field(&ask, TEXT("VOCABULARY"));
            build_part(&ask, value_mark, account);
            build_field(&ask, TEXT("STRUCTURED"));
            send(&answer);
        }
        build_record(&write, account);
        build_field(&write, password.length > 0 && !text_same(password, TEXT("SET"))
                                ? scramble(account, password)
                            : exists && text_same(password, TEXT("SET"))
                                ? record_part(found, 1, 0, 0)
                                : (struct text){});
    }
    struct text why = {};
    answer = module_call_own(storage, built(&write));
    if (write.full || reply_failed(&answer, &why)) {
        reply_error(reply, TEXT("The accounts could not be changed."));
    }
}

void do_delete(const struct request *request, struct builder *reply) {
    (void)request;
    reply_error(reply, TEXT("An account cannot be deleted yet."));
}

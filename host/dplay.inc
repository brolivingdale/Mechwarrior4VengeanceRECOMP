static void am_setup(void);
/* DirectPlay compatibility for a single-process Skirmish session. */
#define DPERR_NOCONNECTION 0x887700aau
#define DPERR_INVALIDPARAM 0x80070057u
#define DPERR_ALREADYINITIALIZED 0x88770005u
#define DPERR_BUFFERTOOSMALL 0x8877001eu
#define DPERR_NOSESSIONS 0x887700dcu
#define DPERR_CANTCREATEPLAYER 0x8877003cu
#define DPERR_INVALIDPLAYER 0x88770096u
#define DPERR_INVALIDFLAGS 0x88770078u
#define DPERR_NOMESSAGES 0x887700beu
#define DPERR_SENDTOOBIG 0x887700e6u
#define DPERR_BUSY 0x8877010eu
#define DPERR_UNAVAILABLE 0x887700fau

enum {
    DP_LOCAL_CONNECTED = 16,
    DP_LOCAL_OPEN = 20,
    DP_LOCAL_DESC = 24,
    DP_DESC_SIZE = 80,
    DP_LOCAL_NAME = DP_LOCAL_DESC + DP_DESC_SIZE,
    DP_LOCAL_PASSWORD = DP_LOCAL_NAME + 256,
    DP_LOCAL_PLAYERS = DP_LOCAL_PASSWORD + 256,
    DP_PLAYER_BYTES = 1056,
    DP_PLAYER_DATA = 536,
    DP_PLAYER_DATA_SIZE = 532,
    DP_PLAYER_DATA_CAPACITY = 512,
    DP_SERVER_PLAYER = 1,
    DP_HOST_PLAYER = 2,
    DP_PLAYER_LOCAL = 0x00000008,
    DP_PLAYER_REMOTE = 0x00000010,
    DP_PLAYER_SERVER = 0x00000100,
    DP_RECEIVE_TO = 2,
    DP_RECEIVE_FROM = 4,
    DP_RECEIVE_PEEK = 8,
    DP_QUEUE_COUNT = DP_LOCAL_PLAYERS + 2 * DP_PLAYER_BYTES,
    DP_QUEUE_START = DP_QUEUE_COUNT + 4,
    DP_MESSAGE_CAPACITY = 1460,
    DP_MESSAGE_BYTES = 12 + DP_MESSAGE_CAPACITY,
    DP_QUEUE_CAPACITY = 16,
    DP_LOCAL_END = DP_QUEUE_START + DP_QUEUE_CAPACITY * DP_MESSAGE_BYTES
};

_Static_assert(DP_LOCAL_END <= 16 + DP_LOCAL_OBJECT_EXTRA,
               "Local DirectPlay state must fit the COM object");

static pthread_mutex_t dp_queue_mutex = PTHREAD_MUTEX_INITIALIZER;

/* Private address advertised only in developer test builds of the flow. */
static const unsigned char dp_local_provider[] = {
    0x24, 0x7a, 0x61, 0xe1, 0x67, 0xf8, 0x22, 0x46,
    0x98, 0x5b, 0x19, 0xde, 0x76, 0xbe, 0x4a, 0x66
};
/* The original shell may request the TCP/IP GUID explicitly. Within the
   development launcher it identifies the same in-process provider. */
static const unsigned char dp_tcpip_provider[] = {
    0xe0, 0x5e, 0xe9, 0x36, 0x77, 0x85, 0xcf, 0x11,
    0x96, 0x0c, 0x00, 0x80, 0xc7, 0x53, 0x4e, 0x82
};

static const unsigned char dp_total_size_id[] = {
    0x60, 0xf5, 0x18, 0x13, 0x2c, 0x91, 0xd0, 0x11,
    0x9d, 0xaa, 0x00, 0xa0, 0xc9, 0x0a, 0x43, 0xcb
};

static const unsigned char dp_service_provider_id[] = {
    0xc0, 0x16, 0xd9, 0x07, 0xaf, 0xe0, 0xcf, 0x11,
    0x9c, 0x4e, 0x00, 0xa0, 0xc9, 0x05, 0x42, 0x5e
};

enum { DP_LOCAL_ADDRESS_SIZE = 60 };

static int dp_local_enabled(void) {
    const char *enabled = getenv("MW4X64_SKIRMISH_DIRECTPLAY");
    return enabled && !strcmp(enabled, "1");
}

static int dp_is_local_provider(uint32_t provider) {
    return provider &&
        (!memcmp(GP(provider), dp_local_provider, 16) ||
         !memcmp(GP(provider), dp_tcpip_provider, 16));
}

static void dp_write_local_address(uint32_t out) {
    memcpy(GP(out), dp_total_size_id, 16);
    W32(out + 16, 4);
    W32(out + 20, DP_LOCAL_ADDRESS_SIZE);
    memcpy(GP(out + 24), dp_service_provider_id, 16);
    W32(out + 40, 16);
    memcpy(GP(out + 44), dp_tcpip_provider, 16);
}

static uint32_t dp_get_local_address(uint32_t out, uint32_t size) {
    if (!size) return DPERR_INVALIDPARAM;
    uint32_t available = R32(size);
    W32(size, DP_LOCAL_ADDRESS_SIZE);
    if (!out || available < DP_LOCAL_ADDRESS_SIZE) return DPERR_BUFFERTOOSMALL;
    dp_write_local_address(out);
    return 0;
}

DEF(dpl_GetConnectionSettings) { RET_STD(4, 0x887703e8u); }   /* DPERR_NOTLOBBIED */
DEF(dpl_SetLobbyMessageEvent) { RET_STD(4, 0); }
DEF(dpl_RegisterApplication) { RET_STD(3, 0); }
DEF(dpl_EnumAddressTypes) { RET_STD(5, 0); }
DEF(dpl_EnumLocalApplications) { RET_STD(4, 0); }
DEF(dpl_CreateAddress) {
    if (dp_local_enabled() && dp_is_local_provider(ARG(1)))
        RET_STD(7, dp_get_local_address(ARG(5), ARG(6)));
    if (ARG(6)) W32(ARG(6), 0);
    RET_STD(7, 0x80004001u);
}

DEF(dpl_CreateCompoundAddress) {
    uint32_t elements = ARG(1), count = ARG(2);
    if (dp_local_enabled() && elements && count <= 16) {
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t element = elements + 24 * i;
            if (!memcmp(GP(element), dp_service_provider_id, 16) &&
                R32(element + 16) == 16 && dp_is_local_provider(R32(element + 20)))
                RET_STD(5, dp_get_local_address(ARG(3), ARG(4)));
        }
    }
    if (ARG(4)) W32(ARG(4), 0);
    RET_STD(5, 0x80004001u);
}
DEF(dpl_ReceiveLobbyMessage) { RET_STD(6, 0x88770460u); }
DEF(dp_EnumConnections) {
    if (dp_local_enabled() && ARG(2) && (ARG(4) == 0 || (ARG(4) & 1))) {
        static uint32_t provider;
        if (!provider) {
            static const char name[] = "Local Skirmish";
            uint32_t address = 32 + sizeof name;
            provider = rtdata_alloc(address + DP_LOCAL_ADDRESS_SIZE);
            memcpy(GP(provider), dp_tcpip_provider, 16);
            dp_write_local_address(provider + address);
            W32(provider + 16, 16); /* 32-bit DPNAME */
            W32(provider + 20, 0);
            W32(provider + 24, provider + 32);
            W32(provider + 28, provider + 32);
            memcpy(GP(provider + 32), name, sizeof name);
        }
        uint32_t address = provider + 32 + sizeof "Local Skirmish";
        gcall(C, ARG(2), 6, provider, address, (uint32_t)DP_LOCAL_ADDRESS_SIZE,
              provider + 16, 1u, ARG(3));
    }
    RET_STD(5, 0);
}
DEF(dp_GetCaps) { uint32_t p = ARG(1); uint32_t sz = R32(p); memset(GP(p) + 4, 0, sz > 4 ? sz - 4 : 0); W32(p + 8, 1460); W32(p + 12, 64); RET_STD(3, 0); }
DEF(dp_Close) {
    uint32_t self = ARG(0);
    pthread_mutex_lock(&dp_queue_mutex);
    W32(self + DP_LOCAL_OPEN, 0);
    memset(GP(self + DP_LOCAL_DESC), 0, DP_QUEUE_START - DP_LOCAL_DESC);
    pthread_mutex_unlock(&dp_queue_mutex);
    RET_STD(1, 0);
}

DEF(dp_InitializeConnection) {
    uint32_t self = ARG(0);
    uint32_t address = ARG(1);
    if (!dp_local_enabled() || !address) RET_STD(3, DPERR_NOCONNECTION);
    int compound = !memcmp(GP(address), dp_total_size_id, 16) &&
        R32(address + 16) == 4 && R32(address + 20) == DP_LOCAL_ADDRESS_SIZE &&
        !memcmp(GP(address + 24), dp_service_provider_id, 16) &&
        R32(address + 40) == 16 && dp_is_local_provider(address + 44);
    if (!compound && !dp_is_local_provider(address)) RET_STD(3, DPERR_NOCONNECTION);
    if (R32(self + DP_LOCAL_CONNECTED)) RET_STD(3, DPERR_ALREADYINITIALIZED);
    W32(self + DP_LOCAL_CONNECTED, 1);
    RET_STD(3, 0);
}

static int dp_valid_session_desc(uint32_t source) {
    return source && R32(source) == DP_DESC_SIZE && R32(source + 40) <= 32;
}

static void dp_store_session_desc(uint32_t self, uint32_t source) {
    uint32_t desc = self + DP_LOCAL_DESC;
    uint32_t current_players = R32(desc + 44);
    memcpy(GP(desc), GP(source), DP_DESC_SIZE);
    memcpy(GP(desc + 8), dp_local_provider, sizeof dp_local_provider);
    W32(desc + 44, current_players);
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t field = desc + 48 + i * 4;
        uint32_t value = R32(field);
        if (!value) continue;
        uint32_t storage = self + DP_LOCAL_NAME + i * 256;
        size_t length = strnlen(GSTR(value), 255);
        memmove(GP(storage), GP(value), length);
        GP(storage)[length] = 0;
        W32(field, storage);
    }
}

DEF(dp_Open) {
    uint32_t self = ARG(0), source = ARG(1);
    if (!R32(self + DP_LOCAL_CONNECTED)) RET_STD(3, DPERR_NOCONNECTION);
    if (ARG(2) != 2 || R32(self + DP_LOCAL_OPEN)) RET_STD(3, DPERR_UNAVAILABLE);
    if (!dp_valid_session_desc(source)) RET_STD(3, DPERR_INVALIDPARAM);

    dp_store_session_desc(self, source);
    W32(self + DP_LOCAL_OPEN, 1);
    RET_STD(3, 0);
}

DEF(dp_SetSessionDesc) {
    uint32_t self = ARG(0), source = ARG(1);
    if (!R32(self + DP_LOCAL_OPEN)) RET_STD(3, DPERR_NOSESSIONS);
    if (ARG(2) != 0 || !dp_valid_session_desc(source))
        RET_STD(3, DPERR_INVALIDPARAM);
    dp_store_session_desc(self, source);
    RET_STD(3, 0);
}

DEF(dp_GetSessionDesc) {
    uint32_t self = ARG(0), out = ARG(1), size = ARG(2);
    if (!size) RET_STD(3, DPERR_INVALIDPARAM);
    if (!R32(self + DP_LOCAL_OPEN)) RET_STD(3, DPERR_NOSESSIONS);
    uint32_t desc = self + DP_LOCAL_DESC;
    uint32_t length = DP_DESC_SIZE;
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t value = R32(desc + 48 + i * 4);
        if (value) length += (uint32_t)strlen(GSTR(value)) + 1;
    }
    uint32_t available = R32(size);
    W32(size, length);
    if (!out || available < length) RET_STD(3, DPERR_BUFFERTOOSMALL);
    memcpy(GP(out), GP(desc), DP_DESC_SIZE);
    uint32_t storage = out + DP_DESC_SIZE;
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t value = R32(desc + 48 + i * 4);
        if (!value) continue;
        size_t bytes = strlen(GSTR(value)) + 1;
        memcpy(GP(storage), GP(value), bytes);
        W32(out + 48 + i * 4, storage);
        storage += (uint32_t)bytes;
    }
    RET_STD(3, 0);
}
static uint32_t dp_player(uint32_t self, uint32_t id) {
    if (!R32(self + DP_LOCAL_OPEN) || id < DP_SERVER_PLAYER || id > DP_HOST_PLAYER)
        return 0;
    return self + DP_LOCAL_PLAYERS + (id - DP_SERVER_PLAYER) * DP_PLAYER_BYTES;
}

static void dp_store_player_name(uint32_t player, uint32_t name) {
    W32(player + 8, 0);
    W32(player + 12, 0);
    W32(player + 16, 0);
    W32(player + 4, 16); /* DPNAME, with pointers to owned strings. */
    for (unsigned i = 0; name && i < 2; ++i) {
        uint32_t source = R32(name + 8 + i * 4);
        if (!source) continue;
        uint32_t destination = player + 20 + i * 256;
        size_t length = strnlen(GSTR(source), 255);
        memcpy(GP(destination), GP(source), length);
        GP(destination)[length] = 0;
        W32(player + 12 + i * 4, destination);
    }
}

DEF(dp_CreatePlayer) {
    uint32_t self = ARG(0), out = ARG(1), name = ARG(2);
    uint32_t data = ARG(4), bytes = ARG(5), flags = ARG(6);
    if (!out || (name && R32(name) != 16) || bytes > DP_PLAYER_DATA_CAPACITY ||
        (bytes && !data))
        RET_STD(7, DPERR_INVALIDPARAM);
    uint32_t id = flags & DP_PLAYER_SERVER ? DP_SERVER_PLAYER : DP_HOST_PLAYER;
    uint32_t player = dp_player(self, id);
    if (!player || R32(player)) RET_STD(7, DPERR_CANTCREATEPLAYER);

    W32(player, flags | DP_PLAYER_LOCAL);
    dp_store_player_name(player, name);
    W32(player + DP_PLAYER_DATA_SIZE, bytes);
    if (bytes) memcpy(GP(player + DP_PLAYER_DATA), GP(data), bytes);
    if (id == DP_HOST_PLAYER) W32(self + DP_LOCAL_DESC + 44, 1);
    W32(out, id);
    RET_STD(7, 0);
}

static uint32_t dp_message(uint32_t self, uint32_t index);
static void dp_remove_message(uint32_t self, uint32_t index, uint32_t count);

DEF(dp_DestroyPlayer) {
    uint32_t self = ARG(0), id = ARG(1), player = dp_player(self, id);
    if (!player || !R32(player)) RET_STD(2, DPERR_INVALIDPLAYER);
    pthread_mutex_lock(&dp_queue_mutex);
    uint32_t count = R32(self + DP_QUEUE_COUNT);
    for (uint32_t i = count; i > 0; --i) {
        uint32_t message = dp_message(self, i - 1);
        if (R32(message) == id || R32(message + 4) == id)
            dp_remove_message(self, i - 1, count--);
    }
    memset(GP(player), 0, DP_PLAYER_BYTES);
    pthread_mutex_unlock(&dp_queue_mutex);
    if (id == DP_HOST_PLAYER) W32(self + DP_LOCAL_DESC + 44, 0);
    RET_STD(2, 0);
}

DEF(dp_EnumPlayers) {
    uint32_t self = ARG(0), callback = ARG(2), context = ARG(3), filter = ARG(4);
    if (!callback) RET_STD(5, DPERR_INVALIDPARAM);
    if (!R32(self + DP_LOCAL_OPEN)) RET_STD(5, DPERR_NOSESSIONS);
    if (filter & DP_PLAYER_REMOTE) RET_STD(5, 0);
    for (uint32_t id = DP_SERVER_PLAYER; id <= DP_HOST_PLAYER; ++id) {
        uint32_t player = dp_player(self, id);
        if (!player) break;
        uint32_t flags = R32(player);
        if (!flags || (filter & DP_PLAYER_SERVER && !(flags & DP_PLAYER_SERVER)))
            continue;
        if (!gcall(C, callback, 5, id, 1u, player + 4, flags, context)) break;
    }
    RET_STD(5, 0);
}

DEF(dp_GetPlayerName) {
    uint32_t player = dp_player(ARG(0), ARG(1)), out = ARG(2), size = ARG(3);
    if (!size) RET_STD(4, DPERR_INVALIDPARAM);
    if (!player || !R32(player)) RET_STD(4, DPERR_INVALIDPLAYER);
    uint32_t name = player + 4;
    uint32_t length = 16;
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t value = R32(name + 8 + 4 * i);
        if (value) length += (uint32_t)strlen(GSTR(value)) + 1;
    }
    uint32_t available = R32(size);
    W32(size, length);
    if (!out || available < length) RET_STD(4, DPERR_BUFFERTOOSMALL);

    memcpy(GP(out), GP(name), 16);
    uint32_t storage = out + 16;
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t field = 8 + 4 * i;
        uint32_t value = R32(name + field);
        if (!value) continue;
        size_t bytes = strlen(GSTR(value)) + 1;
        memcpy(GP(storage), GP(value), bytes);
        W32(out + field, storage);
        storage += (uint32_t)bytes;
    }
    RET_STD(4, 0);
}

DEF(dp_SetPlayerName) {
    uint32_t player = dp_player(ARG(0), ARG(1)), name = ARG(2);
    if (!player || !R32(player)) RET_STD(4, DPERR_INVALIDPLAYER);
    if (!name || R32(name) != 16) RET_STD(4, DPERR_INVALIDPARAM);
    if (name != player + 4) dp_store_player_name(player, name);
    RET_STD(4, 0);
}

DEF(dp_GetPlayerFlags) {
    uint32_t player = dp_player(ARG(0), ARG(1));
    if (!ARG(2)) RET_STD(3, DPERR_INVALIDPARAM);
    if (!player || !R32(player)) RET_STD(3, DPERR_INVALIDPLAYER);
    W32(ARG(2), R32(player));
    RET_STD(3, 0);
}

DEF(dp_GetPlayerData) {
    uint32_t player = dp_player(ARG(0), ARG(1)), out = ARG(2), size = ARG(3);
    if (!size) RET_STD(5, DPERR_INVALIDPARAM);
    if (!player || !R32(player)) RET_STD(5, DPERR_INVALIDPLAYER);
    uint32_t length = R32(player + DP_PLAYER_DATA_SIZE), available = R32(size);
    W32(size, length);
    if (length && (!out || available < length)) RET_STD(5, DPERR_BUFFERTOOSMALL);
    if (length) memcpy(GP(out), GP(player + DP_PLAYER_DATA), length);
    RET_STD(5, 0);
}

DEF(dp_SetPlayerData) {
    uint32_t player = dp_player(ARG(0), ARG(1)), source = ARG(2), length = ARG(3);
    if (length > DP_PLAYER_DATA_CAPACITY || (length && !source))
        RET_STD(5, DPERR_INVALIDPARAM);
    if (!player || !R32(player)) RET_STD(5, DPERR_INVALIDPLAYER);
    if (length) memcpy(GP(player + DP_PLAYER_DATA), GP(source), length);
    W32(player + DP_PLAYER_DATA_SIZE, length);
    RET_STD(5, 0);
}

static uint32_t dp_message(uint32_t self, uint32_t index) {
    return self + DP_QUEUE_START + index * DP_MESSAGE_BYTES;
}

/* Caller holds dp_queue_mutex. */
static void dp_remove_message(uint32_t self, uint32_t index, uint32_t count) {
    uint32_t message = dp_message(self, index);
    memmove(GP(message), GP(message + DP_MESSAGE_BYTES),
            (count - index - 1) * DP_MESSAGE_BYTES);
    W32(self + DP_QUEUE_COUNT, count - 1);
}

static uint32_t dp_send_local(uint32_t self, uint32_t from, uint32_t to,
                              uint32_t data, uint32_t length) {
    uint32_t sender = dp_player(self, from);
    if (!sender || !R32(sender)) return DPERR_INVALIDPLAYER;
    if (length > DP_MESSAGE_CAPACITY) return DPERR_SENDTOOBIG;
    if (length && !data) return DPERR_INVALIDPARAM;
    if (!to) {
        to = from == DP_SERVER_PLAYER ? DP_HOST_PLAYER : DP_SERVER_PLAYER;
        uint32_t peer = dp_player(self, to);
        if (!peer || !R32(peer)) return 0;
    }
    uint32_t receiver = dp_player(self, to);
    if (!receiver || !R32(receiver)) return DPERR_INVALIDPLAYER;
    uint32_t count = R32(self + DP_QUEUE_COUNT);
    if (count == DP_QUEUE_CAPACITY) return DPERR_BUSY;
    uint32_t message = dp_message(self, count);
    W32(message, from);
    W32(message + 4, to);
    W32(message + 8, length);
    if (length) memcpy(GP(message + 12), GP(data), length);
    W32(self + DP_QUEUE_COUNT, count + 1);
    return 0;
}

DEF(dp_Send) {
    if (ARG(3) & ~3u) RET_STD(6, DPERR_INVALIDFLAGS);
    pthread_mutex_lock(&dp_queue_mutex);
    uint32_t result = dp_send_local(ARG(0), ARG(1), ARG(2), ARG(4), ARG(5));
    pthread_mutex_unlock(&dp_queue_mutex);
    RET_STD(6, result);
}

DEF(dp_GetMessageCount) {
    uint32_t self = ARG(0), receiver = ARG(1), out = ARG(2);
    if (!out) RET_STD(3, DPERR_INVALIDPARAM);
    uint32_t result = 0;
    pthread_mutex_lock(&dp_queue_mutex);
    uint32_t count = R32(self + DP_QUEUE_COUNT);
    for (uint32_t i = 0; i < count; ++i)
        if (!receiver || receiver == R32(dp_message(self, i) + 4)) ++result;
    pthread_mutex_unlock(&dp_queue_mutex);
    W32(out, result);
    RET_STD(3, 0);
}

static uint32_t dp_receive_local(uint32_t self, uint32_t from, uint32_t to,
                                 uint32_t flags, uint32_t out, uint32_t size) {
    uint32_t count = R32(self + DP_QUEUE_COUNT);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t message = dp_message(self, i);
        uint32_t sender = R32(message), receiver = R32(message + 4);
        if ((flags & DP_RECEIVE_FROM) && sender != R32(from)) continue;
        if ((flags & DP_RECEIVE_TO) && receiver != R32(to)) continue;

        uint32_t length = R32(message + 8), available = R32(size);
        W32(size, length);
        if (length && (!out || available < length)) return DPERR_BUFFERTOOSMALL;
        if (from) W32(from, sender);
        if (to) W32(to, receiver);
        if (length) memcpy(GP(out), GP(message + 12), length);
        if (!(flags & DP_RECEIVE_PEEK)) dp_remove_message(self, i, count);
        return 0;
    }
    return DPERR_NOMESSAGES;
}

DEF(dp_Receive) {
    uint32_t from = ARG(1), to = ARG(2), flags = ARG(3), size = ARG(5);
    if (!size || ((flags & DP_RECEIVE_FROM) && !from) ||
        ((flags & DP_RECEIVE_TO) && !to)) RET_STD(6, DPERR_INVALIDPARAM);
    pthread_mutex_lock(&dp_queue_mutex);
    uint32_t result = dp_receive_local(ARG(0), from, to, flags, ARG(4), size);
    pthread_mutex_unlock(&dp_queue_mutex);
    RET_STD(6, result);
}
static void dp_setup(void) {
    static int done; if (done) return; done = 1; com_setup();
    M(IF_DPL, "GetConnectionSettings", dpl_GetConnectionSettings); M(IF_DPL, "SetLobbyMessageEvent", dpl_SetLobbyMessageEvent);
    M(IF_DPL, "RegisterApplication", dpl_RegisterApplication); M(IF_DPL, "EnumAddressTypes", dpl_EnumAddressTypes);
    M(IF_DPL, "EnumLocalApplications", dpl_EnumLocalApplications); M(IF_DPL, "CreateAddress", dpl_CreateAddress);
    M(IF_DPL, "CreateCompoundAddress", dpl_CreateCompoundAddress); M(IF_DPL, "ReceiveLobbyMessage", dpl_ReceiveLobbyMessage);
    M(IF_DP4, "EnumConnections", dp_EnumConnections); M(IF_DP4, "GetCaps", dp_GetCaps); M(IF_DP4, "Close", dp_Close);
    M(IF_DP4, "CreatePlayer", dp_CreatePlayer); M(IF_DP4, "DestroyPlayer", dp_DestroyPlayer);
    M(IF_DP4, "EnumPlayers", dp_EnumPlayers); M(IF_DP4, "GetPlayerFlags", dp_GetPlayerFlags);
    M(IF_DP4, "GetPlayerName", dp_GetPlayerName); M(IF_DP4, "SetPlayerName", dp_SetPlayerName);
    M(IF_DP4, "GetPlayerData", dp_GetPlayerData); M(IF_DP4, "SetPlayerData", dp_SetPlayerData);
    M(IF_DP4, "Open", dp_Open); M(IF_DP4, "GetSessionDesc", dp_GetSessionDesc);
    M(IF_DP4, "SetSessionDesc", dp_SetSessionDesc);
    M(IF_DP4, "Send", dp_Send);
    M(IF_DP4, "InitializeConnection", dp_InitializeConnection); M(IF_DP4, "GetMessageCount", dp_GetMessageCount); M(IF_DP4, "Receive", dp_Receive);
}
/* CoCreateInstance for the classes the game creates */
uint32_t com_create_class(uint32_t clsid) {
    uint32_t d = R32(clsid);
    if (d == 0x2fe8f810u) { dp_setup(); return com_new(IF_DPL, 16); }     /* CLSID_DirectPlayLobby */
    if (d == 0xd1eb6d20u) { dp_setup(); return com_new(IF_DP4, 16); }     /* CLSID_DirectPlay */
    if (d == 0x49c47ce5u) { am_setup(); return com_new(IF_AMMS, 48); }    /* CLSID_AMMultiMediaStream */
    return 0;
}

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

typedef struct {
    int number, capacity;
    bool metered, active;
} Room;

typedef struct {
    int id, room;
    char name[50];
    int start, end; // YYYYMMDD, inclusive. Zero end means open-ended.
    bool active;
} Tenant;

static Room *rooms;
static Tenant *tenants;
static int roomCount, tenantCount, lastId;

// Money, kWh and cubic metres use hundredths. Rates use ten-thousandths.
#define MAX_USAGE 100000000LL
#define MAX_RATE 100000000LL
#define MAX_MONEY 1000000000000LL

typedef struct {
    int id, room, days, guests;
    long long groupDays;
    long double kwh;
    long long meter; // Room kWh repeated for roommates, -1 for shared rooms.
    long long energy, fixed, water, paid;
} Share;

typedef struct {
    int period, count;
    long long kwh, common, threshold, firstRate, nextRate, fixed, credit;
    long long volume, water;
    long long weightedDays, unmetered;
    Share *shares;
} Bill;

static Bill *bills;
static int billCount;

typedef struct {
    int period, id, date;
    long long amount;
} Payment;

static Payment *payments;
static int paymentCount;

static void fail(const char *message)
{
    fprintf(stderr, "%s\n", message);
    exit(EXIT_FAILURE);
}

static void *grow(void *items, int count, size_t size)
{
    if (count == INT_MAX || (size_t)count + 1 > (size_t)-1 / size)
        fail("Too many records.");
    void *p = realloc(items, (count + 1) * size);
    if (!p) fail("Out of memory.");
    return p;
}

static int daysInMonth(int period)
{
    int year = period / 100, month = period % 100;
    if (month == 2)
        return 28 + (year % 400 == 0 || (year % 4 == 0 && year % 100 != 0));
    return month == 4 || month == 6 || month == 9 || month == 11 ? 30 : 31;
}

static bool validPeriod(int period)
{
    return period >= 200001 && period <= 999912 &&
           period % 100 >= 1 && period % 100 <= 12;
}

static bool validDate(int date)
{
    return validPeriod(date / 100) && date % 100 >= 1 &&
           date % 100 <= daysInMonth(date / 100);
}

static int tenantDaysInMonth(Tenant t, int period)
{
    int first = period * 100 + 1, last = period * 100 + daysInMonth(period);
    if (t.start > first) first = t.start;
    if (t.end && t.end < last) last = t.end;
    return t.active && last >= first ? last - first + 1 : 0;
}

static bool staying(Tenant t, int day)
{
    return t.active && t.start <= day && (!t.end || day <= t.end);
}

static int occupants(int room, int day, int exceptId)
{
    int count = 0;
    for (int i = 0; i < tenantCount; i++) {
        Tenant t = tenants[i];
        if (t.room == room && t.id != exceptId && staying(t, day)) count++;
    }
    return count;
}

static bool fits(Room room, Tenant t)
{
    // Occupancy can only rise at move-in dates. Exclude the stay being edited.
    if (occupants(room.number, t.start, t.id) >= room.capacity) return false;
    for (int i = 0; i < tenantCount; i++) {
        Tenant other = tenants[i];
        if (other.room == room.number && other.active && other.id != t.id &&
            staying(t, other.start) &&
            occupants(room.number, other.start, t.id) >= room.capacity)
            return false;
    }
    return true;
}

static Room *findRoom(int number)
{
    for (int i = 0; i < roomCount; i++)
        if (rooms[i].number == number) return &rooms[i];
    return NULL;
}

static Tenant *findTenant(int id)
{
    for (int i = 0; i < tenantCount; i++)
        if (tenants[i].id == id) return &tenants[i];
    return NULL;
}

static void prompt(const char *label, char line[256])
{
    for (;;) {
        printf("%s", label);
        fflush(stdout);
        if (!fgets(line, 256, stdin)) {
            if (ferror(stdin)) fail("Input error.");
            exit(EXIT_SUCCESS);
        }
        if (strchr(line, '\n') || feof(stdin)) {
            line[strcspn(line, "\r\n")] = '\0';
            return;
        }
        int c;
        while ((c = getchar()) != '\n' && c != EOF) {}
        puts("Input too long.");
    }
}

static long long number(const char *s, long long max)
{
    if (!*s || s[strspn(s, "0123456789")]) return -1;
    errno = 0;
    long long value = strtoll(s, NULL, 10);
    if (errno || value > max) return -1;
    return value;
}

static int readInt(const char *label, int min, int max)
{
    char line[256];
    for (;;) {
        prompt(label, line);
        long long n = number(line, max);
        if (n >= min) return (int)n;
        printf("Enter a whole number from %d to %d.\n", min, max);
    }
}

static int readDate(const char *label, bool allowZero)
{
    char line[256], extra;
    int y, m, d;
    for (;;) {
        prompt(label, line);
        if (allowZero && !strcmp(line, "0")) return 0;
        if (sscanf(line, "%4d-%2d-%2d%c", &y, &m, &d, &extra) == 3 &&
            m >= 1 && m <= 12 && d >= 1 && d <= 31 &&
            validDate(y * 10000 + m * 100 + d))
            return y * 10000 + m * 100 + d;
        puts("Enter a valid date (YYYY-MM-DD, year 2000 or later).");
    }
}

static bool validName(const char *name)
{
    return strlen(name) < sizeof(tenants[0].name) &&
           name[strspn(name, " \t")] && !strpbrk(name, "|\r\n\t");
}

// Use the original pipe-delimited room and tenant files.
static FILE *openRecords(const char *path)
{
    FILE *file = fopen(path, "r");
    if (!file && errno != ENOENT) fail(path);
    return file;
}

static bool readRecord(FILE *file, char line[512])
{
    if (!fgets(line, 512, file)) {
        if (ferror(file)) fail("Cannot read saved records.");
        fclose(file);
        return false;
    }
    if (!strchr(line, '\n') && !feof(file)) fail("Record too long.");
    line[strcspn(line, "\r\n")] = '\0';
    return true;
}

static char *field(char **line)
{
    char *value = *line;
    if (!value || !*value) fail("Missing field in saved records.");
    char *next = strchr(value, '|');
    if (next) *next++ = '\0';
    *line = next;
    return value;
}

static long long numericField(char **line, long long max)
{
    long long n = number(field(line), max);
    if (n < 0) fail("Invalid number in saved records.");
    return n;
}

static int dateField(char **line)
{
    int y = numericField(line, 9999);
    int m = numericField(line, 12);
    int d = numericField(line, 31);
    return y * 10000 + m * 100 + d;
}

static void loadRecords(void)
{
    char line[512];
    FILE *file = openRecords("rooms.txt");
    while (file && readRecord(file, line)) {
        char *p = line;
        Room r;
        r.number = numericField(&p, INT_MAX);
        r.capacity = numericField(&p, INT_MAX);
        r.metered = numericField(&p, 1);
        r.active = numericField(&p, 1);
        if (p || !r.number || !r.capacity || findRoom(r.number))
            fail("Invalid or duplicate room in rooms.txt.");
        rooms = grow(rooms, roomCount, sizeof *rooms);
        rooms[roomCount++] = r;
    }
    file = openRecords("tenants.txt");
    while (file && readRecord(file, line)) {
        char *p = line;
        Tenant t;
        t.id = numericField(&p, INT_MAX);
        char *name = field(&p);
        if (!validName(name)) fail("Invalid name in tenants.txt.");
        strcpy(t.name, name);
        t.room = numericField(&p, INT_MAX);
        t.start = dateField(&p);
        t.end = dateField(&p);
        t.active = numericField(&p, 1);
        Room *room = findRoom(t.room);
        if (p || !t.id || findTenant(t.id) || !room || !validDate(t.start) ||
            (t.end && (!validDate(t.end) || t.end < t.start)) ||
            (t.active && !fits(*room, t)))
            fail("Invalid, duplicate or over-capacity stay in tenants.txt.");
        if (t.id > lastId) lastId = t.id;
        tenants = grow(tenants, tenantCount, sizeof *tenants);
        tenants[tenantCount++] = t;
    }
}

// Never truncate the previous records if a write fails.
static FILE *startSave(const char *temp)
{
    FILE *file = fopen(temp, "w");
    if (!file) fail("Cannot create temporary file. Changes not saved.");
    return file;
}

static void finishSave(FILE *file, const char *temp, const char *path)
{
    bool ok = !ferror(file);
    if (fclose(file)) ok = false;
#ifdef _WIN32
    if (ok) ok = MoveFileExA(temp, path, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    if (ok) ok = rename(temp, path) == 0;
#endif
    if (!ok) fail("Write failed. Previous records kept.");
}

static void saveTenants(void)
{
    FILE *file = startSave("tenants.txt.tmp");
    for (int i = 0; i < tenantCount; i++) {
        Tenant t = tenants[i];
        fprintf(file, "%d|%s|%d|%d|%d|%d|%d|%d|%d|%d\n", t.id, t.name, t.room,
                t.start / 10000, t.start / 100 % 100, t.start % 100,
                t.end / 10000, t.end / 100 % 100, t.end % 100, t.active);
    }
    finishSave(file, "tenants.txt.tmp", "tenants.txt");
}

static void addRooms(void)
{
    int count = readInt("Number of rooms: ", 1, INT_MAX - roomCount);
    int start = readInt("Starting room number: ", 1, INT_MAX - (count - 1));
    for (int i = 0; i < count; i++) {
        if (findRoom(start + i)) {
            printf("Room %d already exists.\n", start + i);
            return;
        }
    }
    for (int i = 0; i < count; i++) {
        Room r = {.number = start + i, .active = true};
        printf("Room %d\n", r.number);
        r.capacity = readInt("Capacity: ", 1, INT_MAX);
        r.metered = readInt("Electricity submeter (1 yes, 0 no): ", 0, 1);
        rooms = grow(rooms, roomCount, sizeof *rooms);
        rooms[roomCount++] = r;
    }
    FILE *file = startSave("rooms.txt.tmp");
    for (int i = 0; i < roomCount; i++) {
        Room r = rooms[i];
        fprintf(file, "%d|%d|%d|%d\n", r.number, r.capacity, r.metered, r.active);
    }
    finishSave(file, "rooms.txt.tmp", "rooms.txt");
    puts("Rooms saved.");
}

static int readPeriod(void)
{
    char line[256], extra;
    int year, month;
    for (;;) {
        prompt("Billing month (YYYY-MM): ", line);
        if (sscanf(line, "%4d-%2d%c", &year, &month, &extra) == 2 &&
            month >= 1 && month <= 12 && validPeriod(year * 100 + month))
            return year * 100 + month;
        puts("Enter a valid month, year 2000 or later.");
    }
}

static long long readDecimal(const char *label, int digits, long long max)
{
    char line[256];
    long long scale = digits == 2 ? 100 : 10000;
    for (;;) {
        prompt(label, line);
        char *dot = strchr(line, '.');
        long long fraction = 0;
        if (dot) {
            *dot++ = '\0';
            int length = (int)strlen(dot);
            fraction = length > digits ? -1 : number(dot, scale - 1);
            while (length++ < digits) fraction *= 10;
        }
        long long whole = number(line, max / scale);
        if (whole >= 0 && fraction >= 0 && whole * scale + fraction <= max)
            return whole * scale + fraction;
        printf("Enter 0 to %.*f with up to %d decimal places.\n",
               digits, (double)max / scale, digits);
    }
}

static Bill *findBill(int period)
{
    for (int i = 0; i < billCount; i++)
        if (bills[i].period == period) return &bills[i];
    return NULL;
}

static Share *findShare(Bill *b, int id)
{
    for (int i = 0; i < b->count; i++)
        if (b->shares[i].id == id) return &b->shares[i];
    return NULL;
}

static bool changesBill(Tenant t)
{
    for (int i = 0; i < billCount; i++) {
        Bill *b = &bills[i];
        Share *s = findShare(b, t.id);
        if (tenantDaysInMonth(t, b->period) != (s ? s->days : 0)) {
            printf("Stay conflicts with posted bill %04d-%02d.\n",
                   b->period / 100, b->period % 100);
            return true;
        }
    }
    return false;
}

static long long grossEnergy(const Bill *b)
{
    long long low = b->threshold ? b->threshold : b->kwh;
    return (low * b->firstRate + (b->kwh - low) * b->nextRate + 5000) / 10000;
}

static long long total(const Share *s)
{
    return s->energy + s->fixed + s->water;
}

static void printBill(const Bill *b)
{
    printf("\nBoardMate %04d-%02d   %.2f kWh   %.2f m3\n",
           b->period / 100, b->period % 100, b->kwh / 100.0, b->volume / 100.0);
    printf("Energy %.2f + fixed %.2f - brownout credit %.2f + water %.2f = %.2f\n",
           grossEnergy(b) / 100.0, b->fixed / 100.0, b->credit / 100.0,
           b->water / 100.0, (grossEnergy(b) + b->fixed - b->credit + b->water) / 100.0);
    printf("Weighted days %lld  Common %.2f kWh  Unmetered %.2f kWh\n",
           b->weightedDays, b->common / 100.0, b->unmetered / 100.0);
    puts("ID  Tenant  Room  Days  Guest-nights  Electricity  Water  Total  kWh");
    for (int i = 0; i < b->count; i++) {
        Share *s = &b->shares[i];
        Tenant *t = findTenant(s->id);
        printf("#%d  %s  %d  %d  %d  %.2f  %.2f  %.2f  %.2f\n", t->id, t->name, t->room,
               s->days, s->guests, (s->energy + s->fixed) / 100.0,
               s->water / 100.0, total(s) / 100.0, (double)s->kwh / 100.0);
    }
}

static void saveLedger(void)
{
    FILE *file = startSave("ledger.txt.tmp");
    for (int i = 0; i < billCount; i++) {
        Bill *b = &bills[i];
        fprintf(file, "B|%d|%d|%lld|%lld|%lld|%lld|%lld|%lld|%lld|%lld|%lld\n",
                b->period, b->count, b->kwh, b->common, b->threshold, b->firstRate,
                b->nextRate, b->fixed, b->credit, b->volume, b->water);
        for (int j = 0; j < b->count; j++) {
            Share *s = &b->shares[j];
            fprintf(file, "S|%d|%d|%d|%lld|%lld|%lld|%lld\n", s->id, s->days,
                    s->guests, s->meter + 1, s->energy, s->fixed, s->water);
        }
    }
    for (int i = 0; i < paymentCount; i++) {
        Payment p = payments[i];
        fprintf(file, "P|%d|%d|%d|%lld\n", p.period, p.id, p.date, p.amount);
    }
    finishSave(file, "ledger.txt.tmp", "ledger.txt");
}

static void postBill(Bill b)
{
    bills = grow(bills, billCount, sizeof *bills);
    bills[billCount++] = b;
}

static void addPayment(Payment p)
{
    Bill *b = findBill(p.period);
    Share *s = b ? findShare(b, p.id) : NULL;
    if (!s || !validDate(p.date) || !p.amount || p.amount > total(s) - s->paid)
        fail("Invalid payment in ledger.txt.");
    payments = grow(payments, paymentCount, sizeof *payments);
    payments[paymentCount++] = p;
    s->paid += p.amount;
}

// Rebuild the same denominators for the preview and any later receipt.
static void usageBreakdown(Bill *b)
{
    b->weightedDays = 0;
    b->unmetered = b->kwh - b->common;
    long long sharedDays = 0;
    for (int i = 0; i < b->count; i++) {
        Share *s = &b->shares[i];
        b->weightedDays += s->days + s->guests;
        if (s->meter < 0) {
            sharedDays += s->days + s->guests;
            continue;
        }
        s->groupDays = 0;
        bool first = true;
        for (int j = 0; j < b->count; j++) {
            Share *other = &b->shares[j];
            if (other->room != s->room) continue;
            if (other->meter != s->meter) fail("Conflicting room readings.");
            if (j < i) first = false;
            s->groupDays += other->days + other->guests;
        }
        if (first) b->unmetered -= s->meter;
    }
    if (b->unmetered < 0 || (b->unmetered && !sharedDays))
        fail("Electricity readings do not balance.");
    for (int i = 0; i < b->count; i++) {
        Share *s = &b->shares[i];
        if (s->meter < 0) s->groupDays = sharedDays;
        long long groupKwh = s->meter < 0 ? b->unmetered : s->meter;
        long double weight = s->days + s->guests;
        s->kwh = b->common * weight / b->weightedDays + groupKwh * weight / s->groupDays;
    }
}

static void loadLedger(void)
{
    char line[512];
    FILE *file = openRecords("ledger.txt");
    while (file && readRecord(file, line)) {
        char *p = line;
        char *type = field(&p);
        if (!strcmp(type, "P")) {
            Payment payment;
            payment.period = numericField(&p, 999912);
            payment.id = numericField(&p, INT_MAX);
            payment.date = numericField(&p, 99991231);
            payment.amount = numericField(&p, 3 * MAX_MONEY);
            if (p) fail("Unexpected payment field.");
            addPayment(payment);
            continue;
        }
        if (strcmp(type, "B")) fail("Unknown ledger record.");
        Bill b = {0};
        b.period = numericField(&p, 999912);
        int count = numericField(&p, tenantCount);
        b.kwh = numericField(&p, MAX_USAGE);
        b.common = numericField(&p, b.kwh);
        b.threshold = numericField(&p, b.kwh);
        b.firstRate = numericField(&p, MAX_RATE);
        b.nextRate = numericField(&p, MAX_RATE);
        b.fixed = numericField(&p, MAX_MONEY);
        b.credit = numericField(&p, grossEnergy(&b));
        b.volume = numericField(&p, MAX_USAGE);
        b.water = numericField(&p, MAX_MONEY);
        if (p || !count || !validPeriod(b.period) || findBill(b.period))
            fail("Invalid or duplicate bill in ledger.txt.");
        b.shares = calloc(count, sizeof *b.shares);
        if (!b.shares) fail("Out of memory.");
        long long energy = grossEnergy(&b) - b.credit, fixed = b.fixed, water = b.water;
        for (; b.count < count; b.count++) {
            if (!readRecord(file, line)) fail("Incomplete bill in ledger.txt.");
            p = line;
            if (strcmp(field(&p), "S")) fail("Missing tenant charge.");
            Share *s = &b.shares[b.count];
            s->id = numericField(&p, INT_MAX);
            s->days = numericField(&p, daysInMonth(b.period));
            s->guests = numericField(&p, 1000000);
            s->meter = numericField(&p, b.kwh + 1) - 1;
            s->energy = numericField(&p, energy);
            s->fixed = numericField(&p, fixed);
            s->water = numericField(&p, water);
            Tenant *t = findTenant(s->id);
            if (p || !t || !s->days || findShare(&b, s->id) ||
                tenantDaysInMonth(*t, b.period) != s->days)
                fail("Invalid tenant charge in ledger.txt.");
            s->room = t->room;
            energy -= s->energy;
            fixed -= s->fixed;
            water -= s->water;
        }
        if (energy || fixed || water) fail("Ledger totals do not balance.");
        usageBreakdown(&b);
        postBill(b);
    }
}

// Round cumulative shares so that every category adds up to the billed cents.
static long long portion(long long amount, long double used, long long units,
                         long long *allocated)
{
    long long target = units ? (long long)(amount * used / units + 0.5L) : 0;
    long long part = target - *allocated;
    *allocated = target;
    return part;
}

static void allocateBill(Bill *b)
{
    long long remaining = b->kwh;
    bool shared = false, metered = false;
    for (int i = 0; i < b->count; i++) {
        Share *s = &b->shares[i];
        if (!findRoom(s->room)->metered) {
            shared = true;
            continue;
        }
        metered = true;
        int j = 0;
        while (j < i && b->shares[j].room != s->room) j++;
        if (j < i) s->meter = b->shares[j].meter;
        else {
            printf("Room %d (%.2f kWh remaining)\n", s->room, remaining / 100.0);
            s->meter = readDecimal("Submeter kWh used: ", 2, remaining);
            remaining -= s->meter;
        }
    }
    b->common = shared ? 0 : remaining;
    if (shared && remaining && metered)
        b->common = readDecimal("Common kWh (rest goes to unmetered rooms): ", 2, remaining);
    usageBreakdown(b);

    long long days = 0, energy = 0, fixed = 0, water = 0;
    long double used = 0;
    for (int i = 0; i < b->count; i++) {
        Share *s = &b->shares[i];
        days += s->days + s->guests;
        used += s->kwh;
        if (i == b->count - 1) used = b->kwh;
        s->energy = portion(grossEnergy(b) - b->credit, used, b->kwh, &energy);
        s->fixed = portion(b->fixed, days, b->weightedDays, &fixed);
        s->water = portion(b->water, days, b->weightedDays, &water);
    }
}

static void monthlyBill(void)
{
    Bill b = {.period = readPeriod()};
    Bill *saved = findBill(b.period);
    if (saved) {
        puts("Already posted. Showing saved bill.");
        printBill(saved);
        return;
    }
    for (int i = 0; i < tenantCount; i++) {
        Tenant t = tenants[i];
        int days = tenantDaysInMonth(t, b.period);
        if (!days) continue;
        printf("#%d %s, room %d, %d day(s)\n", t.id, t.name, t.room, days);
        int guests = readInt("Guest-nights hosted: ", 0, 1000000);
        b.shares = grow(b.shares, b.count, sizeof *b.shares);
        b.shares[b.count++] = (Share){
            .id = t.id, .room = t.room, .days = days, .guests = guests, .meter = -1
        };
    }
    if (!b.count) {
        puts("No occupants for this month.");
        return;
    }
    b.kwh = readDecimal("House electricity (kWh): ", 2, MAX_USAGE);
    if (b.kwh) {
        b.firstRate = readDecimal("Electricity rate per kWh: ", 4, MAX_RATE);
        b.threshold = readDecimal("First tier kWh (0 for flat rate): ", 2, b.kwh);
        if (b.threshold && b.threshold < b.kwh)
            b.nextRate = readDecimal("Rate per additional kWh: ", 4, MAX_RATE);
    }
    b.fixed = readDecimal("Fixed electricity charge: ", 2, MAX_MONEY);
    printf("Energy before credit: %.2f\n", grossEnergy(&b) / 100.0);
    b.credit = readDecimal("Eligible brownout credit amount (0 if none): ", 2, grossEnergy(&b));
    b.volume = readDecimal("Water used (m3): ", 2, MAX_USAGE);
    b.water = readDecimal("Water bill amount: ", 2, MAX_MONEY);
    allocateBill(&b);
    printBill(&b);
    if (!readInt("Post final bill and lock this month (1 yes, 0 cancel): ", 0, 1)) {
        free(b.shares);
        puts("Bill cancelled.");
        return;
    }
    postBill(b);
    saveLedger();
    puts("Bill posted.");
}

static void printPayments(FILE *out, int period, int id)
{
    for (int i = 0; i < paymentCount; i++) {
        Payment p = payments[i];
        if (p.period == period && p.id == id)
            fprintf(out, "  Payment #%d  %04d-%02d-%02d  %.2f\n", i + 1,
                    p.date / 10000, p.date / 100 % 100, p.date % 100, p.amount / 100.0);
    }
}

static void receipt(const Bill *b, const Share *s)
{
    Tenant *t = findTenant(s->id);
    char path[64], temp[72];
    snprintf(path, sizeof path, "receipt-%04d-%02d-%d.txt", b->period / 100,
             b->period % 100, t->id);
    snprintf(temp, sizeof temp, "%s.tmp", path);
    FILE *file = startSave(temp);
    fprintf(file, "BoardMate | Utility receipt | %04d-%02d\n", b->period / 100, b->period % 100);
    fprintf(file, "Tenant #%d  %s  | Room %d\n", t->id, t->name, t->room);
    fprintf(file, "Occupancy: %d days + %d guest-nights\n\n", s->days, s->guests);
    fprintf(file, "House electricity: %.2f kWh, including %.2f common kWh\n",
            b->kwh / 100.0, b->common / 100.0);
    if (s->meter >= 0) fprintf(file, "Room submeter: %.2f kWh\n", s->meter / 100.0);
    else fprintf(file, "Unmetered rooms: %.2f kWh\n", b->unmetered / 100.0);
    fprintf(file, "Your share of %s usage: %d of %lld weighted days\n",
            s->meter < 0 ? "unmetered" : "room", s->days + s->guests, s->groupDays);
    fprintf(file, "Your share of common usage, fixed charge and water: %d of %lld weighted days\n",
            s->days + s->guests, b->weightedDays);
    fprintf(file, "Your electricity including common usage: %.3f kWh\n", (double)s->kwh / 100.0);
    fprintf(file, "Rate: %.4f per kWh", b->firstRate / 10000.0);
    if (b->threshold && b->threshold < b->kwh)
        fprintf(file, " for first %.2f kWh, then %.4f per kWh",
                b->threshold / 100.0, b->nextRate / 10000.0);
    fprintf(file, "\nHouse energy: %.2f less brownout credit %.2f\n",
            grossEnergy(b) / 100.0, b->credit / 100.0);
    fprintf(file, "House fixed charge: %.2f\nHouse water: %.2f m3, %.2f\n\n",
            b->fixed / 100.0, b->volume / 100.0, b->water / 100.0);
    fprintf(file, "Your energy after credit   %12.2f\nYour fixed charge          %12.2f\n"
                  "Your water                 %12.2f\nTotal                      %12.2f\n",
            s->energy / 100.0, s->fixed / 100.0, s->water / 100.0, total(s) / 100.0);
    printPayments(file, b->period, t->id);
    fprintf(file, "Paid                       %12.2f\nBalance                    %12.2f\n%s\n",
            s->paid / 100.0, (total(s) - s->paid) / 100.0,
            total(s) == s->paid ? "PAID IN FULL" : "PAYMENT DUE");
    finishSave(file, temp, path);
    printf("Receipt saved to %s\n", path);
}

static void account(void)
{
    Tenant *t = findTenant(readInt("Tenant ID: ", 1, INT_MAX));
    if (!t) {
        puts("Unknown tenant.");
        return;
    }
    printf("Account #%d  %s  Room %d\n", t->id, t->name, t->room);
    long long balance = 0;
    for (int i = 0; i < billCount; i++) {
        Bill *b = &bills[i];
        Share *s = findShare(b, t->id);
        if (!s) continue;
        printf("%04d-%02d  Billed %.2f  Paid %.2f  Due %.2f\n",
               b->period / 100, b->period % 100, total(s) / 100.0, s->paid / 100.0,
               (total(s) - s->paid) / 100.0);
        printPayments(stdout, b->period, t->id);
        balance += total(s) - s->paid;
    }
    printf("Outstanding balance: %.2f\n", balance / 100.0);
}

static void paymentOrReceipt(bool pay)
{
    Bill *b = findBill(readPeriod());
    if (!b) {
        puts("No bill posted for that month.");
        return;
    }
    int id = readInt("Tenant ID: ", 1, INT_MAX);
    Share *s = findShare(b, id);
    if (!s) {
        puts("Tenant not billed this month.");
        return;
    }
    long long due = total(s) - s->paid;
    printf("%s  Balance: %.2f\n", findTenant(id)->name, due / 100.0);
    if (pay && due) {
        Payment p = {.period = b->period, .id = id};
        p.date = readDate("Payment date (YYYY-MM-DD): ", false);
        p.amount = readDecimal("Payment amount (0 cancels): ", 2, due);
        if (!p.amount) return;
        printf("Apply %.2f to #%d for %04d-%02d?\n", p.amount / 100.0, id,
               p.period / 100, p.period % 100);
        if (!readInt("Confirm (1 yes, 0 cancel): ", 0, 1)) return;
        addPayment(p);
        saveLedger();
        printf("Payment #%d saved. Balance: %.2f\n", paymentCount, (total(s) - s->paid) / 100.0);
    }
    receipt(b, s);
}

static void forecast(void)
{
    if (!billCount) {
        puts("Post a monthly bill first.");
        return;
    }
    // ponytail: use up to three recent bills. Revisit seasonality with longer histories.
    int before = INT_MAX, next = 0, count = 0;
    long long kwh = 0, volume = 0, power = 0, water = 0;
    printf("Based on:");
    while (count < 3 && count < billCount) {
        Bill *b = NULL;
        for (int i = 0; i < billCount; i++)
            if (bills[i].period < before && (!b || bills[i].period > b->period))
                b = &bills[i];
        before = b->period;
        if (!count) next = before % 100 == 12 ? (before / 100 + 1) * 100 + 1 : before + 1;
        printf(" %04d-%02d", before / 100, before % 100);
        kwh += b->kwh;
        volume += b->volume;
        power += grossEnergy(b) + b->fixed - b->credit;
        water += b->water;
        count++;
    }
    power = (power + count / 2) / count;
    water = (water + count / 2) / count;
    printf("\nForecast %04d-%02d (monthly average)\n", next / 100, next % 100);
    printf("Electricity: %.2f kWh, %.2f\nWater: %.2f m3, %.2f\nEstimated total: %.2f\n",
           kwh / (100.0 * count), power / 100.0, volume / (100.0 * count),
           water / 100.0, (power + water) / 100.0);
}

static void manageStay(bool edit)
{
    Tenant t = {.active = true};
    Tenant *existing = NULL;
    if (edit) {
        existing = findTenant(readInt("Tenant ID: ", 1, INT_MAX));
        if (!existing || !existing->active) {
            puts("No such active record.");
            return;
        }
        t = *existing;
        printf("Updating %s in room %d\n", t.name, t.room);
    } else {
        if (lastId == INT_MAX) fail("No tenant IDs left.");
        t.id = lastId + 1;
        t.room = readInt("Room number: ", 1, INT_MAX);
        Room *room = findRoom(t.room);
        if (!room || !room->active) {
            puts("Room unavailable.");
            return;
        }
        char name[256];
        do {
            prompt("Name (1-49 bytes, no pipes or tabs): ", name);
        } while (!validName(name));
        strcpy(t.name, name);
        t.start = readDate("Move-in (YYYY-MM-DD): ", false);
    }
    t.end = readDate("Move-out (YYYY-MM-DD or 0 for open stay): ", true);
    if (t.end && t.end < t.start) {
        puts("Move-out precedes move-in.");
        return;
    }
    if (!fits(*findRoom(t.room), t)) {
        puts("Room full during this stay.");
        return;
    }
    if (changesBill(t)) return;
    if (edit) *existing = t;
    else {
        tenants = grow(tenants, tenantCount, sizeof *tenants);
        tenants[tenantCount++] = t;
        lastId = t.id;
    }
    saveTenants();
    printf("Saved tenant #%d.\n", t.id);
}

static void listRecords(void)
{
    int day = readDate("Occupancy date (YYYY-MM-DD): ", false);
    for (int i = 0; i < roomCount; i++) {
        Room r = rooms[i];
        printf("Room %d  %d/%d occupied  %s%s\n", r.number,
               occupants(r.number, day, 0), r.capacity,
               r.metered ? "submeter" : "shared", r.active ? "" : " (inactive)");
    }
    puts("ID  Name  Room  Move-in  Move-out  Status  Days this month");
    for (int i = 0; i < tenantCount; i++) {
        Tenant t = tenants[i];
        printf("#%d  %s  %d  %04d-%02d-%02d  ", t.id, t.name, t.room,
               t.start / 10000, t.start / 100 % 100, t.start % 100);
        if (t.end) printf("%04d-%02d-%02d", t.end / 10000, t.end / 100 % 100, t.end % 100);
        else printf("open");
        printf("  %s  %d\n", !t.active ? "Inactive" : staying(t, day) ? "Staying" :
               day < t.start ? "Not moved in" : "Moved out", tenantDaysInMonth(t, day / 100));
    }
}

int main(void)
{
    loadRecords();
    loadLedger();
    printf("Loaded %d room(s), %d tenant(s).\n", roomCount, tenantCount);
    for (;;) {
        puts("\nBoardMate   1 Occupancy   2 Add rooms   3 Add tenant   4 Set move-out");
        puts("            5 Create or view bill   6 Account   7 Payment   8 Receipt   9 Forecast");
        int choice = readInt("0 Exit > ", 0, 9);
        if (!choice) break;
        switch (choice) {
        case 1: listRecords(); break;
        case 2: addRooms(); break;
        case 3: manageStay(false); break;
        case 4: manageStay(true); break;
        case 5: monthlyBill(); break;
        case 6: account(); break;
        case 7: paymentOrReceipt(true); break;
        case 8: paymentOrReceipt(false); break;
        case 9: forecast(); break;
        }
    }
    for (int i = 0; i < billCount; i++) free(bills[i].shares);
    free(payments);
    free(bills);
    free(tenants);
    free(rooms);
    return 0;
}

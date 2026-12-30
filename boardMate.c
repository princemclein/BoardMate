#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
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
    char *end;
    errno = 0;
    long long value = strtoll(s, &end, 10);
    if (errno || end == s || *end || value < 0 || value > max) return -1;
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
    printf("Loaded %d room(s), %d tenant(s).\n", roomCount, tenantCount);
    for (;;) {
        puts("\nBoardMate   1 Occupancy   2 Add rooms   3 Add tenant   4 Set move-out");
        int choice = readInt("0 Exit > ", 0, 4);
        if (!choice) break;
        switch (choice) {
        case 1: listRecords(); break;
        case 2: addRooms(); break;
        case 3: manageStay(false); break;
        case 4: manageStay(true); break;
        }
    }
    free(tenants);
    free(rooms);
    return 0;
}

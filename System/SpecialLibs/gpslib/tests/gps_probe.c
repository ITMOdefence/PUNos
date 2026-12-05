#include <special/gps.h>
#include <punos/syscall/syscall.h>

static void print(const char *text)
{
    usize length = 0;

    while (text[length])
        length++;

    write(1, text, length);
}

static void print_number(i64 value)
{
    char buffer[32];
    usize length = 0;

    if (value < 0) {
        print("-");
        value = -value;
    }

    do {
        buffer[length++] = '0' + value % 10;
        value /= 10;
    } while (value);

    while (length > 0) {
        length--;
        write(1, &buffer[length], 1);
    }
}

static void print_fix(const GpsFix *fix)
{
    print("[GPS] latitude_e7=");
    print_number(fix->latitude_e7);

    print(" longitude_e7=");
    print_number(fix->longitude_e7);

    if (fix->has_altitude) {
        print(" altitude_mm=");
        print_number(fix->altitude_mm);
    }

    print(" satellites=");
    print_number(fix->satellites);

    print("\n");
}

static void pause_briefly(void)
{
    struct timespec delay = {0, 20000000};
    nanosleep(&delay, NULL);
}

int main(void)
{
    GpsReceiver receiver;
    GpsFix fix;
    GpsReadStatus status;

    ErrorCode error = gps_receiver_open(
        &receiver, 9000
    );

    if (error != CORE_OK) {
        print("[GPS] Cannot open receiver: ");
        print_number(error);
        print("\n");
        return 1;
    }

    print("[GPS] Listening on port 9000\n");

    for (;;) {
        if (receiver.client_fd < 0) {
            error = gps_receiver_accept(&receiver);

            if (error == CORE_WOULD_BLOCK ||
                error == CORE_INTERRUPTED) {
                pause_briefly();
                continue;
            }

            if (error != CORE_OK) {
                print("[GPS] Accept error: ");
                print_number(error);
                print("\n");
                pause_briefly();
                continue;
            }

            print("[GPS] Bridge connected\n");
        }

        error = gps_receiver_read(
            &receiver, &status, &fix
        );

        if (error == CORE_WOULD_BLOCK ||
            error == CORE_INTERRUPTED) {
            pause_briefly();
            continue;
        }

        if (error != CORE_OK) {
            print("[GPS] Read error or disconnect: ");
            print_number(error);
            print("\n");
            pause_briefly();
            continue;
        }

        if (status == GPS_READ_STATUS_FIX_READY)
            print_fix(&fix);

        if (status == GPS_READ_STATUS_NO_FIX)
            print("[GPS] No fix\n");
    }
}

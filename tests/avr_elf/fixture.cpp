#include <avr/pgmspace.h>
volatile int output = 4;
volatile int zero;
const char sample[] PROGMEM = "abc";
struct Data { unsigned a : 3; unsigned char b[2]; };
volatile Data object = { 3, {1, 2} };
namespace demo {
volatile int counter = 7;
__attribute__((noinline)) int sum(int input) {
    volatile int frame = input + output;
    int local = frame * 3;
    if (input > 0) { int nested = input + local; zero = nested; }
    return local + counter;
}
}
int main() { for (;;) output = demo::sum(object.a + pgm_read_byte(sample)); }

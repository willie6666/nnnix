#include "nnnix.h"
static volatile uint8_t data[8188];
int main(void) { data[0] = 1; data[8187] = 2; return data[0] + data[8187]; }

/* rand and srand as the GameCube's C library (MSL, rand.c) has them: values
 * from 0 to 32767 and the same sequence. The game scales rand() by 1/32768
 * at hundreds of call sites (LoadUnloadSet::shuffle_order, effects, AI);
 * newlib's rand goes up to 2^31 - 1, which sent those indices far out of
 * their arrays. These definitions take the place of newlib's. */

static unsigned long int next = 1;

int rand(void) {
    next = next * 1103515245 + 12345;
    return (int)((next >> 16) & 0x7fff);
}

void srand(unsigned int seed) {
    next = seed;
}

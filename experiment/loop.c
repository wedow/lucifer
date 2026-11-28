#include <stddef.h>

void affine_loop(const double *restrict input, double *restrict output,
                 size_t length, double factor, double offset)
{
    for (size_t i = 0; i < length; ++i)
        output[i] = input[i] * factor + offset;
}

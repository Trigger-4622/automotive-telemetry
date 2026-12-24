#pragma once
/**
 * @file Picture.h
 * @brief The last drive as a picture (SVG) for Home Assistant's image entity:
 *        the road it took, coloured by speed, and the speed over time.
 *
 * The road's shape is worked out from the speed and the turn rate: right in
 * shape, not lined up with a map, and turned so that it fills the picture.
 */
#include "LogBook.h"

/** Takes the picture a piece at a time: it is never in memory whole. */
struct PictureSink {
    virtual ~PictureSink() {}
    virtual void write(const char *data, size_t n) = 0;
};
/** Draw it. @return how many bytes it was - the same again for the same track. */
size_t drawPicture(const Track &t, const Drive &d, PictureSink *out);

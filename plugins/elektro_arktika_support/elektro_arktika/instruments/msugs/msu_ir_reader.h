#pragma once

#include <cstdint>
#include "image/image.h"

namespace elektro_arktika
{
    namespace msugs
    {
        class MSUIRReader
        {
        private:
            unsigned short *imageBuffer[7];
            unsigned short msuLineBuffer[12044];

        public:
            int frames;
            double timestamp_sum = 0;
            uint64_t timestamp_count = 0;
            double first_timestamp = -1;

        public:
            MSUIRReader();
            ~MSUIRReader();
            void pushFrame(uint8_t *data);
            image::Image getImage(int channel);
            double meanTimestamp() const;
            double firstTimestamp() const;
        };
    } // namespace msugs
} // namespace elektro_arktika
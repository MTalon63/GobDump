#pragma once

#include "common/dsp/block.h"
#include "s2_defs.h"
#include "common/dsp/demod/constellation.h"
#include "codings/dvb-s2/s2_scrambling.h"
#include "codings/dvb-s2/s2_deinterleaver.h"
#include "utils/binary.h"
#include <array>

/*
DVB-S2 PLL, meant to frequency & phase-recover
a synchronized DVB-S2 frame.
*/
namespace dvbs2
{
    class S2BBToSoft : public dsp::Block<complex_t, int8_t>
    {
    private:
        s2_plscodes pls;
        dvbs2::S2Scrambling descrambler;

        int8_t *soft_slots_buffer;
        std::array<std::shared_ptr<dsp::constellation_t>, 128> vcm_constellations;
        std::array<std::shared_ptr<dvbs2::S2Deinterleaver>, 128> vcm_deinterleavers;

    public:
        bool vcm = false;
        S2FrameCodeQueue *frame_codes = nullptr;
        S2FrameCodeQueue output_codes;

        void work();

        int checkSyncMarker(uint64_t marker, uint64_t totest)
        {
            int errors = 0;
            for (int i = 59; i >= 0; i--)
            {
                bool markerBit, testBit;
                markerBit = satdump::getBit<uint64_t>(marker, i);
                testBit = satdump::getBit<uint64_t>(totest, i);
                if (markerBit != testBit)
                    errors++;
            }
            return errors;
        }

    public:
        int detect_modcod;
        bool detect_shortframes;
        bool detect_pilots;

        bool pilots = false;

        int frame_slot_count;
        std::shared_ptr<dsp::constellation_t> constellation;
        std::shared_ptr<dvbs2::S2Deinterleaver> deinterleaver;

    public:
        S2BBToSoft(std::shared_ptr<dsp::stream<complex_t>> input);
        void setVcmConfig(int code, std::shared_ptr<dsp::constellation_t> value, std::shared_ptr<dvbs2::S2Deinterleaver> deinterleaver)
        {
            vcm_constellations[code] = std::move(value);
            vcm_deinterleavers[code] = std::move(deinterleaver);
        }
        std::shared_ptr<dsp::constellation_t> getVcmConstellation(int code) { return vcm_constellations[code]; }
        ~S2BBToSoft();
    };
}
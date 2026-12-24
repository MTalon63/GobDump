#include "dvbs2_bb_to_soft.h"

#include "logger.h"

namespace dvbs2
{
    S2BBToSoft::S2BBToSoft(std::shared_ptr<dsp::stream<complex_t>> input)
        : Block(input)
    {
        soft_slots_buffer = new int8_t[64800 * 5];
    }

    S2BBToSoft::~S2BBToSoft()
    {
        delete[] soft_slots_buffer;
    }

    void S2BBToSoft::work()
    {
        int nsamples = input_stream->read();
        if (nsamples <= 0)
        {
            input_stream->flush();
            return;
        }

        int active_code = 0;
        int active_slots = frame_slot_count;
        int pilots_enabled = pilots;
        auto active_constellation = constellation;
        auto active_deinterleaver = deinterleaver;
        if (vcm)
        {
            active_code = frame_codes ? frame_codes->pop() : -1;
            if (active_code < 0)
            {
                input_stream->flush();
                return;
            }
            active_slots = s2_frame_slots(active_code);
            if (active_slots <= 0 || active_code >= 128 || !vcm_constellations[active_code] || !vcm_deinterleavers[active_code])
            {
                input_stream->flush();
                return;
            }
            pilots_enabled = active_code & 1;
            active_constellation = vcm_constellations[active_code];
            active_deinterleaver = vcm_deinterleavers[active_code];
        }

        // Decode PLS for display/debug only; frame config comes from sync in VCM mode.
        int best_header = 0;
        {
            uint64_t plheader = 0;
            for (int y = 0; y < 64; y++)
            {
                bool value = (input_stream->readBuf[26 + y] * complex_t(cos(-M_PI / 4), sin(-M_PI / 4))).real > 0;
                plheader = plheader << 1 | !value;
            }

            int header_diffs = 64;
            for (int c = 0; c < 128; c++)
            {
                int differences = checkSyncMarker(pls.codewords[c], plheader);
                if (differences < header_diffs)
                {
                    best_header = c;
                    header_diffs = differences;
                }
            }
        }

        detect_modcod = best_header >> 2;
        detect_shortframes = best_header & 2;
        detect_pilots = best_header & 1;
        if (vcm)
        {
            detect_modcod = active_code >> 2;
            detect_shortframes = active_code & 2;
            detect_pilots = active_code & 1;
        }

        int pilots_offset = 0;

        // Derandomize and decode slots
        auto _lut = active_constellation->acquire_lut_view();
        descrambler.reset();
        const int data_syms = active_slots * 90;
        for (int i = 0; i - pilots_offset < data_syms; i++)
        {
            // A 36-symbol pilot block follows every 16 slots (1440 data symbols); the PL
            // scrambler still runs over pilots, so descramble them but don't demap them.
            complex_t sym = descrambler.descramble(input_stream->readBuf[90 + i]);
            int d = i - pilots_offset;
            if (pilots_enabled && d > 0 && d % 1440 == 0 && (i - d) / 36 < d / 1440)
            {
                pilots_offset++;
                continue;
            }
            active_constellation->demod_soft_lut_view(_lut, sym, &soft_slots_buffer[d * active_constellation->getBitsCnt()]);
        }

        active_deinterleaver->deinterleave(soft_slots_buffer, output_stream->writeBuf);

        input_stream->flush();
        if (vcm)
            output_codes.push(active_code);
        // FECFRAME LLR length is always the coded frame size: modulation chooses
        // slots such that n_slots * 90 * bits_per_symbol == LDPC frame bits.
        output_stream->swap(active_slots * 90 * active_constellation->getBitsCnt());
    }
}
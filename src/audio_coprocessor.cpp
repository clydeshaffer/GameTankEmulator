#include "SDL_inc.h"
#include <stdio.h>
#include <stdlib.h>
#include <fstream>
#include <cmath>

#include "audio_coprocessor.h"
#include "emulator_config.h"

void AudioCoprocessor::ram_write(uint16_t address, uint8_t value) {
	state.ram[address & 0xFFF] = value;
}

uint8_t AudioCoprocessor::ram_read(uint16_t address) {
	return state.ram[address & 0xFFF];
}

void AudioCoprocessor::register_write(uint16_t address, uint8_t value) {
    //printf("audio register %x written with %x\n", (address), value);
	switch(address & 7) {
		case ACP_RESET:
			state.resetting = true;
            state.irqCounter = 255;
            break;
		case ACP_NMI:
            SDL_LockAudioDevice(state.device);
            state.cpu->NMI();
            state.cpu->Run(state.cycles_per_sample, state.cycle_counter);
#ifdef WRAPPER_MODE
            state.cpu->Run(state.cycles_per_sample, state.cycle_counter);
#endif
            SDL_UnlockAudioDevice(state.device);
			break;
		case ACP_RATE:
			state.irqRate = (((value << 1) & 0xFE) | (value & 1));
            state.running = (value & 0x80) != 0;
            state.cycles_per_sample = state.irqRate * state.clkMult;
            state.samples_per_frame = 315000000 / (88 * 256 * 60);
            break;
		default:
			break;
	}
}

void AudioCoprocessor::fill_audio(void *udata, uint8_t *stream, int len) {
    ACPState *state = (ACPState*) udata;
    int16_t *stream16 = (int16_t*) stream;

    // If emulation is paused, just fill buffer with zeroes without advancing the apu
    if (state->isEmulationPaused) {
        for(int i = 0; i < len/sizeof(int16_t); i++) {
            if(stream16 != NULL) {
            stream16[i] = 0;
            }

            state->fade_in_samples--;
            if((state->fade_in_samples == 0) && (state->fading_out)) {
                state->fading_out = false;
                state->isMuted = true;
            }
        }

        return;
    }

    for(int i = 0; i < len/sizeof(int16_t); i++) {
        if(stream16 != NULL) {
            stream16[i] = state->dacReg;
            stream16[i] -= 128;

            float gain = 1.0f;
            if ((state->fade_in_samples > 0) && (state->fade_in_total > 0)) {
                gain = 1.0f - (static_cast<float>(state->fade_in_samples) / static_cast<float>(state->fade_in_total));
                if(gain < 0.5f) gain = 0.0f;
                else {
                    gain = (gain - 0.5f) * 2.0f;
                }
                if(state->fading_out) {
                    gain = 1.0f - gain;
                }
                state->fade_in_samples--;
                if((state->fade_in_samples == 0) && (state->fading_out)) {
                    state->fading_out = false;
                    state->isMuted = true;
                }
                gain = (std::sin((((gain * M_PI) - (M_PI/2.0f)))) / 2.0f) + 0.5f;
            }

            stream16[i] *= state->volume;

            stream16[i] = static_cast<int16_t>(static_cast<float>(stream16[i] * gain));

            stream16[i] *= state->isMuted ? 0 : 1;
        }
        state->irqCounter -= state->clksPerHostSample;
        if(!state->fading_out) {
            while(state->irqCounter < 0 && state->irqRate > 0) {
                if(state->resetting) {
                    state->resetting = false;
                    state->cpu->Reset();
                }
                state->irqCounter += state->irqRate;
                state->cycle_counter = 0;
                if(state->running) {
                    state->cpu->IRQ();
                    state->cpu->ClearIRQ();
                    state->cpu->Run(state->cycles_per_sample, state->cycle_counter);
                }
            }
        }
        
    }
}

ACPState* AudioCoprocessor::singleton_acp_state;

uint8_t ACP_MemoryRead(uint16_t address) {
    return AudioCoprocessor::singleton_acp_state->ram[address & 0xFFF];
}

uint8_t ACP_CPUSync(uint16_t address) {
    uint8_t opcode = ACP_MemoryRead(address);
    if(opcode == 0x40) {
        //If opcode is ReTurn from Interrupt
        AudioCoprocessor::singleton_acp_state->last_irq_cycles = AudioCoprocessor::singleton_acp_state->cycle_counter;
    }
    return opcode;
}

void ACP_MemoryWrite(uint16_t address, uint8_t value) {
    AudioCoprocessor::singleton_acp_state->ram[address & 0xFFF] = value;
    if(address & 0x8000) {
        AudioCoprocessor::singleton_acp_state->dacReg = value;
    }
}

const char* AudioFormatString(SDL_AudioFormat f) {
    switch(f) {
        case AUDIO_S8: return "AUDIO_S8";
        case AUDIO_U8: return "AUDIO_U8";
        case AUDIO_S16LSB: return "AUDIO_S16LSB";
        case AUDIO_S16MSB: return "AUDIO_S16MSB";
        //case AUDIO_S16SYS: return "AUDIO_S16SYS";
        case AUDIO_U16LSB: return "AUDIO_U16LSB";
        case AUDIO_U16MSB: return "AUDIO_U16MSB";
        //case AUDIO_U16SYS: return "AUDIO_U16SYS";
        case AUDIO_S32LSB: return "AUDIO_S32LSB";
        case AUDIO_S32MSB: return "AUDIO_S32MSB";
        //case AUDIO_S32SYS: return "AUDIO_S32SYS";
        case AUDIO_F32LSB: return "AUDIO_F32LSB";
        case AUDIO_F32MSB: return "AUDIO_F32MSB";
        //case AUDIO_F32SYS: return "AUDIO_F32SYS";
        default: return "UNKNOWN";
    }
}

void ACP_CPUStopped() {
}

void AudioCoprocessor::StartAudio() {
    SDL_AudioSpec wanted, obtained;
    
    /* Set the audio format */
    wanted.freq = 44100;
    wanted.format = AUDIO_S16SYS;
    wanted.channels = 1;    /* 1 = mono, 2 = stereo */
    wanted.samples = 512;  /* Good low-latency value for callback */
    wanted.callback = fill_audio;
    wanted.userdata = &state;

    SDL_InitSubSystem(SDL_INIT_AUDIO);

    state.device = SDL_OpenAudioDevice(NULL, 0, &wanted, &obtained, 0);

    /* Open the audio device, forcing the desired format */
    if (state.device  == 0 ) {
        fprintf(stdout, "Couldn't open audio: %s\n", SDL_GetError());
    } else {
        printf("Opened audio device:\n\tFreq: %d\n\tFormat %s\n\tChannels: %d\n\tSamples: %d\n",
            obtained.freq, AudioFormatString(obtained.format), obtained.channels, obtained.samples);
        state.clksPerHostSample = 315000000 / (88 * obtained.freq);
        state.fade_in_total = obtained.freq / 4;
        state.fade_in_samples = state.fade_in_total;
        SDL_PauseAudioDevice(state.device, 0);
    }
}

AudioCoprocessor::AudioCoprocessor() {
	AudioCoprocessor::singleton_acp_state = &state;

    state.cpu = new mos6502(ACP_MemoryRead, ACP_MemoryWrite, ACP_CPUStopped, ACP_CPUSync);

    state.irqCounter = 0;
    state.irqRate = 0;
    state.resetting = false;
    state.running = false;
    state.clksPerHostSample = 0;
    state.cycles_per_sample = 1024;
    state.samples_per_frame = 233;
    state.last_irq_cycles = 0;
    state.volume = 256;
    state.isMuted = false;
    state.isEmulationPaused = true;
    state.clkMult = 4;
    state.dacReg = 128;
    state.fading_out = false;
    state.fade_in_samples = 0;
	state.fade_in_total = 1000; //just in case it goes uninitialized

	for(int i = 0; i < AUDIO_RAM_SIZE; i ++) {
		state.ram[i] = rand() % 256;
	}

    if(!EmulatorConfig::noSound) {
        StartAudio();
    } else {
        state.clksPerHostSample = 1024;
    }

	return;
}

void AudioCoprocessor::dump_ram(const char* filename) {
    ofstream dumpfile (filename, ios::out | ios::binary);
    dumpfile.write((char*) state.ram, 4096);
    dumpfile.close();
}

uint16_t AudioCoprocessor::get_irq_cycle_count() {
    return state.last_irq_cycles;
}

void AudioCoprocessor::fade_out() {
    state.fading_out = true;
    state.fade_in_samples = state.fade_in_total;
}

bool AudioCoprocessor::is_fading() {
    return state.fading_out;
}

void AudioCoprocessor::shutdown() {
    if(state.device != 0) {
        SDL_CloseAudioDevice(state.device);
    }
}
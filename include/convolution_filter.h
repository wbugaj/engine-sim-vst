#ifndef ATG_ENGINE_SIM_CONVOLUTION_FILTER_H
#define ATG_ENGINE_SIM_CONVOLUTION_FILTER_H

#include "filter.h"

class ConvolutionFilter : public Filter {
    public:
        ConvolutionFilter();
        virtual ~ConvolutionFilter();

        void initialize(int samples);
        virtual float f(float sample) override;
        virtual void destroy() override;

        int getSampleCount() const { return m_sampleCount; }
        float *getImpulseResponse() { return m_impulseResponse; }

    protected:
        // 2 * m_sampleCount floats. Every input sample is written twice, at
        // m_shiftOffset and m_shiftOffset + m_sampleCount, so the newest-first
        // history window is always contiguous and the dot product is one flat
        // loop with no wrap-around branch.
        float *m_shiftRegister;
        int m_shiftOffset;

        float *m_impulseResponse;
        int m_sampleCount;
};

#endif /* ATG_ENGINE_SIM_CONVOLUTION_FILTER_H */

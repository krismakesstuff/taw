taw_stock_plugin(grain
    NAME "taw Grain"
    CODE TwGr
    INSTRUMENT
    CATEGORY Instrument Synth
    SOURCES Plugin.cpp)

# The recorded wavetables' spectra, made by tools/build_waves.py from the files in tools/waves.txt.
juce_add_binary_data(taw_grain_waves NAMESPACE taw_grain_data HEADER_NAME GrainWaves.h SOURCES Waves.bin)
set_target_properties(taw_grain_waves PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(taw_grain PRIVATE taw_grain_waves)

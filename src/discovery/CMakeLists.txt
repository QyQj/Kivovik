target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES
        discovery.ixx
    PRIVATE FILE_SET implementation_modules TYPE CXX_MODULES FILES
        browse_records.cpp
        publication.cpp
    PRIVATE
        discovery.cpp
)

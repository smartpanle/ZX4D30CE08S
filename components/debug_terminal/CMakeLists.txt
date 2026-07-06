set(requires )

idf_component_register(
    SRC_DIRS . 
    INCLUDE_DIRS . ./include/
    REQUIRES ${requires}
    PRIV_INCLUDE_DIRS
    PRIV_REQUIRES
)

# Declares what this extension's processors need as a target of its own, which every pipeline
# links, e.g. a vendor's SDK kept in this folder:
#   add_library(vendor_sdk_for_falcon INTERFACE)
#   target_include_directories(vendor_sdk_for_falcon SYSTEM INTERFACE vendor_sdk/include)
#   target_link_directories(vendor_sdk_for_falcon INTERFACE vendor_sdk/lib)
#   target_link_libraries(vendor_sdk_for_falcon INTERFACE vendor_sdk)

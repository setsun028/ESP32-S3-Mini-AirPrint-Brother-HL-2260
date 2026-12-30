# Printer drivers (printer_driver.h): one source file per printer family.
idf_component_register(SRCS "printers.c" "canon_pixma.c" "canon_ufr2.c" "tp_label.c" "brother_hbp.c" "brother_laser.c" "xprinter_xp58ts.c"
                            "hp_pcl3gui.c" "hp_deskjet.c"
                       INCLUDE_DIRS "include"
                       REQUIRES airprint canon_bjl)

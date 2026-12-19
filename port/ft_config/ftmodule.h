/*
 * Pruned FreeType 2.10 module table for ArkEPass FreeRTOS.
 * Retains only OTF (CFF/SFNT), TTF (TrueType/SFNT), autofit, pshinter,
 * psaux/psnames, and smooth antialiased renderer.
 * Removes unused legacy drivers: BDF, PCF, PFR, Type1, Type42, CID, WinFNT,
 * raster1, LCD/LCDV renderers (~200 KiB savings).
 */

FT_USE_MODULE( FT_Module_Class, autofit_module_class )
FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
FT_USE_MODULE( FT_Driver_ClassRec, cff_driver_class )
FT_USE_MODULE( FT_Module_Class, psaux_module_class )
FT_USE_MODULE( FT_Module_Class, psnames_module_class )
FT_USE_MODULE( FT_Module_Class, pshinter_module_class )
FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
FT_USE_MODULE( FT_Renderer_Class, ft_smooth_renderer_class )

   if (consumer->info.stage == MESA_SHADER_FRAGMENT) {
      nir_foreach_shader_out_variable(mw_out, producer) {
         nir_variable *mw_in = nir_find_variable_with_location(consumer, nir_var_shader_in, mw_out->data.location);
         mw_out->data.interpolation = mw_in && mw_out->data.location >= VARYING_SLOT_VAR0 ? mw_in->data.interpolation : INTERP_MODE_NONE;
      }
   }

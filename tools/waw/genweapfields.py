# src/bgame/bg_weapons_load_obj.cpp (weaponDefFields) -> src/waw/waw_t5_weapon_fields.inc. Run from the repository root.
import re
lo = open('src/bgame/bg_weapons_load_obj.cpp').read()
fields = re.findall(r'\{ "([^"]+)", (\d+), (\d+) \}', lo.split('cspField_t weaponDefFields')[1].split('};')[0])
o = ['// generated from bgame/bg_weapons_load_obj.cpp (weaponDefFields) by tools/waw/genweapfields.py: each weapon-file key,',
     '// its offset in WeaponFullDef and its parse type - what the converter writes Black Ops weapons from',
     'static const T5WeaponField kT5WeaponFields[] = {']
o += [f'    {{ "{k}", {off}, {t} }},' for k, off, t in fields]
o.append('};')
open('src/waw/waw_t5_weapon_fields.inc', 'w').write('\n'.join(o) + '\n')
print(len(fields), 'keys')

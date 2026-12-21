# Checks

Every health check CANary ships with, generated from the vehicle profiles by
`tools/gen_checks_doc.py`. Limits are in the units the profiles use (metric); the web page
and Glovebox show them in the units you chose.

A check counts only while its conditions hold, and gives a verdict once they have held for
long enough in total. Before that it is listed as waiting. If the car does not report a
reading the check needs, it is listed as not available.

The limits are starting points drawn from service literature and owner experience, set so
that a healthy engine passes with room to spare. They are not manufacturer test
specifications. If your car proves one of them wrong, please
[open an issue](https://github.com/au12/CANary/issues).

| Check | Reports | Runs on | Worst level |
| --- | --- | --- | --- |
| [Boost pressure](#boost-pressure) | Boost below target | Any car | Critical |
| [Boost overshoot](#boost-overshoot) | Boost above target | Any car | Critical |
| [Intake air temperature](#intake-air-temperature) | Intake air much hotter than outside | Any car | Warning |
| [Fuel mixture at idle](#fuel-mixture-at-idle) | Running lean at idle / Running rich at idle | Any car | Warning |
| [Fuel mixture under load](#fuel-mixture-under-load) | Running lean under load / Running rich under load | Any car | Critical |
| [Fuel mixture, bank to bank](#fuel-mixture-bank-to-bank) | Cylinder banks disagree on fuel | Any car | Warning |
| [High-pressure fuel](#high-pressure-fuel) | Fuel rail pressure below target | Volkswagen EA888 Gen 3 | Critical |
| [Low-pressure fuel](#low-pressure-fuel) | Low-side fuel pressure low | Volkswagen EA888 Gen 3 | Critical |
| [Fuel pump effort](#fuel-pump-effort) | Fuel pump working near its limit | Volkswagen EA888 Gen 3 | Advisory |
| [Low-pressure fuel (BMW N55)](#low-pressure-fuel-bmw-n55) | Low-side fuel pressure low | BMW N55 | Critical |
| [Knock control](#knock-control) | Engine pulling ignition timing | Volkswagen EA888 Gen 3 | Critical |
| [Knock, cylinder to cylinder](#knock-cylinder-to-cylinder) | One cylinder knocks more than the others | Volkswagen EA888 Gen 3 | Warning |
| [Misfires](#misfires) | Misfires counted | Volkswagen EA888 Gen 3 | Critical |
| [Pre-ignition](#pre-ignition) | Pre-ignition events this drive | Volkswagen EA888 Gen 3 | Warning |
| [Ignition timing, cylinder to cylinder](#ignition-timing-cylinder-to-cylinder) | One cylinder is pulling timing | BMW N55 | Warning |
| [Misfires (BMW N55)](#misfires-bmw-n55) | Misfires counted | BMW N55 | Critical |
| [Intake cam adaptation](#intake-cam-adaptation) | Intake cam timing has drifted | Volkswagen EA888 Gen 3 | Warning |
| [Exhaust cam adaptation](#exhaust-cam-adaptation) | Exhaust cam timing has drifted | Volkswagen EA888 Gen 3 | Warning |
| [Variable valve timing](#variable-valve-timing) | Cam timing not following its target | Volkswagen EA888 Gen 3 | Warning |
| [Variable valve timing (BMW N55)](#variable-valve-timing-bmw-n55) | Cam timing not following its target | BMW N55 | Warning |
| [Coolant temperature](#coolant-temperature) | Engine running hot | Any car | Critical |
| [Warm-up time](#warm-up-time) | Slow to warm up | Any car | Warning |
| [Oil temperature](#oil-temperature) | Oil running hot | Any car | Critical |
| [Oil level](#oil-level) | Oil level low | Volkswagen EA888 Gen 3 | Warning |
| [Oil pressure](#oil-pressure) | Oil pressure low | BMW N55 | Critical |
| [Transmission temperature](#transmission-temperature) | Transmission running hot | BMW N55 | Critical |
| [Transmission temperature (Volkswagen Tiguan (2018+))](#transmission-temperature-volkswagen-tiguan-2018) | Transmission running hot | Volkswagen Tiguan (2018+) | Critical |
| [Torque converter when cruising](#torque-converter-when-cruising) | Torque converter slipping at a steady cruise | Volkswagen Tiguan (2018+) | Warning |
| [Charging voltage](#charging-voltage) | Charging voltage low | Any car | Critical |
| [Over-voltage](#over-voltage) | Charging voltage too high | Any car | Critical |
| [Battery at rest](#battery-at-rest) | Battery low after standing | Any car | Warning |
| [Battery while starting](#battery-while-starting) | Battery sags hard while starting | Any car | Warning |
| [Battery charge](#battery-charge) | Battery low on charge | Volkswagen Group MQB | Warning |
| [Catalyst temperature](#catalyst-temperature) | Catalyst running hot | Any car | Critical |
| [Self-test history](#self-test-history) | Trouble codes were cleared recently | Any car | Advisory |

## Boost

### Boost pressure

Reports **Boost below target**.

| | |
| --- | --- |
| Counts while | hard acceleration above 2000 rpm: `accel_pedal > 60 && rpm > 2000 && boost_target > baro + 35` |
| Measures | the 90th percentile of `boost_target - boost_actual` |
| Verdict | skips the first 2 seconds each time the conditions begin; needs 6 seconds in total |
| Advisory, warning, critical | above 12 kPa, above 20 kPa, above 35 kPa |
| Profile | `generic-obd2`, id `boost_under_target` |

The turbo is not delivering the pressure requested. This often shows up here before a P0299 code or limp mode.

Common causes: boost leak (charge pipes, couplers, intercooler); diverter (recirculation) valve leaking; wastegate actuator or its control; PCV valve failure; worn turbocharger.

### Boost overshoot

Reports **Boost above target**.

| | |
| --- | --- |
| Counts while | hard acceleration above 2000 rpm: `accel_pedal > 60 && rpm > 2000 && boost_target > baro + 35` |
| Measures | the 90th percentile of `max(boost_actual - boost_target, 0)` |
| Verdict | skips the first 2 seconds each time the conditions begin; needs 6 seconds in total |
| Advisory, warning, critical | none, above 30 kPa, above 45 kPa |
| Profile | `generic-obd2`, id `boost_over_target` |

More boost than requested stresses the engine and can trigger an overboost code (P0234).

Common causes: wastegate sticking closed; boost control solenoid or its vacuum lines; boost pressure sensor.

### Intake air temperature

Reports **Intake air much hotter than outside**.

| | |
| --- | --- |
| Counts while | driving at road speed: `speed > 50 && rpm > 1000` |
| Measures | the 90th percentile of `intake_air_temp - ambient_temp` |
| Verdict | needs 2 minutes in total |
| Advisory, warning, critical | above 32 °C, above 45 °C, none |
| Profile | `generic-obd2`, id `charge_temp_rise` |

Hot intake air costs power and makes the engine pull ignition timing.

Common causes: intercooler blocked or its airflow obstructed; heat soak after stop-and-go driving; intake temperature sensor fault.

## Fuel mixture

### Fuel mixture at idle

Reports **Running lean at idle** on the high side and **Running rich at idle** on the low side.

| | |
| --- | --- |
| Counts while | idling with a warm engine: `rpm > 500 && rpm < 1100 && speed < 3 && coolant_temp > 70` |
| Measures | the average of `fuel_trim_b1` |
| Verdict | skips the first 3 seconds each time the conditions begin; needs 30 seconds in total |
| Advisory, warning, critical | above 9%, above 15%, none |
| Low side | below −9%, below −15%, none |
| Profile | `generic-obd2`, id `fuel_trim_idle` |

Extra fuel at idle that fades as load rises points to air getting in after the air meter. Left alone it leads to rough idle and lean codes (P0171).

Common causes: vacuum or intake leak (hoses, PCV valve, intake manifold gasket); leaking brake booster line; dirty or failing air mass / pressure sensor; exhaust leak ahead of the oxygen sensor.

On the low side: The engine is getting more fuel than it asks for at idle.

Common causes: leaking injector; purge valve stuck open; fuel in the oil from many short trips; air sensor reading high.

### Fuel mixture under load

Reports **Running lean under load** on the high side and **Running rich under load** on the low side.

| | |
| --- | --- |
| Counts while | accelerating with a warm engine: `engine_load > 60 && rpm > 2000 && coolant_temp > 70` |
| Measures | the average of `fuel_trim_b1` |
| Verdict | skips the first 1 seconds each time the conditions begin; needs 12 seconds in total |
| Advisory, warning, critical | above 9%, above 14%, above 22% |
| Low side | below −10%, below −15%, none |
| Profile | `generic-obd2`, id `fuel_trim_load` |

Needing extra fuel when working hard means fuel delivery is not keeping up, or the engine is under-reading its air. Lean under load is the dangerous direction for a turbo engine.

Common causes: weak fuel pump or clogged filter; high-pressure pump or its cam follower wearing; air mass sensor under-reading; boost leak after the air meter.

On the low side: The engine is getting more fuel than it asks for when working hard.

Common causes: leaking or over-delivering injector; fuel pressure too high; boost leak on engines that measure air by flow; air sensor reading high.

### Fuel mixture, bank to bank

Reports **Cylinder banks disagree on fuel**.

| | |
| --- | --- |
| Counts while | driving with a warm engine: `coolant_temp > 70 && rpm > 500` |
| Measures | the average of `abs(fuel_trim_b1 - fuel_trim_b2)` |
| Verdict | needs 2 minutes in total |
| Advisory, warning, critical | above 7%, above 12%, none |
| Profile | `generic-obd2`, id `fuel_trim_bank_split` |

A fault on one side only: one bank is compensating for something the other is not.

Common causes: intake leak on one bank; injector or oxygen sensor on one bank; exhaust leak on one bank.

## Fuel delivery

### High-pressure fuel

Reports **Fuel rail pressure below target**.

| | |
| --- | --- |
| Counts while | accelerating above 1500 rpm: `rpm > 1500 && engine_load > 40 && rail_pressure_target > 3000` |
| Measures | the 90th percentile of `(rail_pressure_target - rail_pressure) / rail_pressure_target * 100` |
| Verdict | skips the first 1.5 seconds each time the conditions begin; needs 10 seconds in total |
| Advisory, warning, critical | above 9%, above 15%, above 25% |
| Profile | `vw-ea888-gen3`, id `rail_pressure_low` |

The high-pressure fuel system is not keeping up with demand.

Common causes: high-pressure fuel pump; low-side pump or filter not feeding it; fuel pressure regulator valve; leaking injector.

### Low-pressure fuel

Reports **Low-side fuel pressure low**.

| | |
| --- | --- |
| Counts while | the engine running: `rpm > 600` |
| Measures | the lowest value of `lp_fuel_pressure` |
| Verdict | needs 60 seconds in total |
| Advisory, warning, critical | none, below 330 kPa, below 250 kPa |
| Profile | `vw-ea888-gen3`, id `lp_fuel_low` |

The in-tank pump feeds the high-pressure pump. If it sags, the engine leans out under load.

Common causes: in-tank fuel pump; fuel pump control module; clogged fuel filter.

### Fuel pump effort

Reports **Fuel pump working near its limit**.

| | |
| --- | --- |
| Counts while | accelerating above 1500 rpm: `rpm > 1500 && engine_load > 50` |
| Measures | the 95th percentile of `fuel_pump_duty` |
| Verdict | needs 20 seconds in total |
| Advisory, warning, critical | above 90%, none, none |
| Profile | `vw-ea888-gen3`, id `fuel_pump_effort` |

The engine tells the in-tank pump how hard to run for the pressure it wants. A healthy pump on a stock engine has plenty in hand; one driven close to its maximum is either asked for more than it can give (a tune, a blocked filter) or getting weak. Most Tiguans have no low-side pressure sensor, so the pump's effort is the best early sign.

Common causes: ageing in-tank fuel pump; clogged fuel filter; low voltage at the pump (wiring, connector, fuel pump control module); fuel demand raised by a tune.

### Low-pressure fuel (BMW N55)

Reports **Low-side fuel pressure low**.

| | |
| --- | --- |
| Counts while | firm acceleration: `rpm > 600 && accel_pedal > 45` |
| Measures | the lowest value of `lp_fuel_pressure` |
| Verdict | skips the first 0.5 seconds each time the conditions begin; needs 6 seconds in total |
| Advisory, warning, critical | none, below 400 kPa, below 300 kPa |
| Profile | `bmw-n55`, id `lp_fuel_low` |

The pump in the tank feeds the high-pressure pump on the engine at roughly 500 kPa (5 bar). If that supply sags when the engine is working hard, the high-pressure pump runs short and the engine loses power or misfires.

Common causes: A tired in-tank fuel pump; A blocked fuel filter; A failing fuel pump control module; more fuel demand than the stock pump can meet (a tune, or ethanol blends).

## Ignition

### Knock control

Reports **Engine pulling ignition timing**.

| | |
| --- | --- |
| Counts while | firm acceleration with a warm engine: `accel_pedal > 45 && rpm > 1800 && coolant_temp > 70` |
| Measures | the 95th percentile of `knock_retard_worst` |
| Verdict | skips the first 0.5 seconds each time the conditions begin; needs 6 seconds in total |
| Advisory, warning, critical | above 3.5°, above 5°, above 8° |
| Profile | `vw-ea888-gen3`, id `knock_retard` |

A little knock retard is normal. Consistently large corrections mean the engine is protecting itself and giving up power.

Common causes: low-octane or poor fuel; carbon build-up on intake valves and pistons; hot intake air (see intake air temperature); worn spark plugs or wrong heat range; oil dilution or low oil quality.

### Knock, cylinder to cylinder

Reports **One cylinder knocks more than the others**.

| | |
| --- | --- |
| Counts while | firm acceleration with a warm engine: `accel_pedal > 45 && rpm > 1800 && coolant_temp > 70` |
| Measures | the 90th percentile of `knock_retard_spread` |
| Verdict | skips the first 0.5 seconds each time the conditions begin; needs 6 seconds in total |
| Advisory, warning, critical | above 3°, above 4.5°, none |
| Profile | `vw-ea888-gen3`, id `knock_one_cylinder` |

When a single cylinder stands out, the cause is local to it.

Common causes: spark plug or ignition coil on that cylinder; injector spray pattern or flow; carbon deposits in that cylinder.

### Misfires

Reports **Misfires counted**.

| | |
| --- | --- |
| Counts while | the engine running: `rpm > 500` |
| Measures | the highest value of `misfire_total` |
| Verdict | needs 60 seconds in total |
| Advisory, warning, critical | above 8, above 20, above 60 |
| Profile | `vw-ea888-gen3`, id `misfires` |

The engine computer keeps a running count of misfires over the last few thousand engine turns. A few now and then are normal on any engine; a count that climbs means one cylinder is not burning its charge. Misfires send unburnt fuel into the catalytic converter, and a flashing check-engine light means stop driving hard now.

Common causes: ignition coil or spark plug; injector; intake leak; carbon build-up on intake valves; low compression.

### Pre-ignition

Reports **Pre-ignition events this drive**.

| | |
| --- | --- |
| Counts while | the engine running: `rpm > 400` |
| Measures | the change over the drive in `preignition_count` |
| Verdict | needs 60 seconds in total |
| Advisory, warning, critical | above 0, above 4, none |
| Profile | `vw-ea888-gen3`, id `preignition` |

Pre-ignition is the fuel and air in a cylinder lighting before the spark, usually under heavy throttle at low engine speed: pulling away hard, merging, or climbing in a high gear. The engine computer counts every event and protects the engine by enriching the mixture and pulling timing for a while. An occasional event happens to any small turbocharged engine; several in one drive, or a count that keeps rising, is worth acting on, because repeated pre-ignition can crack pistons and ring lands.

Common causes: fuel of a lower octane than the engine needs for hard driving; engine oil that is old, low, or does not meet the specification in the owner's manual (newer oils resist pre-ignition better); carbon deposits in the combustion chambers; full throttle at low engine speed in a high gear (lugging), heavily loaded or towing.

### Ignition timing, cylinder to cylinder

Reports **One cylinder is pulling timing**.

| | |
| --- | --- |
| Counts while | firm acceleration with a warm engine: `accel_pedal > 45 && rpm > 1800 && coolant_temp > 70` |
| Measures | the 90th percentile of `timing_spread` |
| Verdict | skips the first 0.5 seconds each time the conditions begin; needs 6 seconds in total |
| Advisory, warning, critical | above 4°, above 6°, none |
| Profile | `bmw-n55`, id `timing_one_cylinder` |

The engine computer backs off the spark on any cylinder where it hears knock. A cylinder that is held back much further than the others, drive after drive, is being protected from something. A gear change can cause a short spread across all cylinders, which is why this looks at most of the time under load rather than the single worst moment.

Common causes: A worn or cracked spark plug, or a failing ignition coil, on that cylinder; A fuel injector on that cylinder that is leaking or partly blocked; low-octane or poor fuel; carbon build-up on the intake valves; A tune that asks for more timing than the fuel allows.

### Misfires (BMW N55)

Reports **Misfires counted**.

| | |
| --- | --- |
| Counts while | the engine running: `rpm > 500` |
| Measures | the highest value of `misfire_total` |
| Verdict | needs 60 seconds in total |
| Advisory, warning, critical | above 2, above 12, above 60 |
| Profile | `bmw-n55`, id `misfires` |

A misfire is a cylinder that did not burn its charge. A handful on a cold start is common. Regular misfires send unburnt fuel into the exhaust, where it overheats the catalytic converter.

Common causes: ignition coils (a common wear part on this engine); worn spark plugs; A leaking or blocked fuel injector; A split charge pipe or intake leak; carbon build-up on the intake valves.

## Valve timing

### Intake cam adaptation

Reports **Intake cam timing has drifted**.

| | |
| --- | --- |
| Counts while | the engine running: `rpm > 500` |
| Measures | the latest value of `abs(cam_adapt_in)` |
| Verdict | needs 5 seconds in total |
| Advisory, warning, critical | above 3°, above 5°, none |
| Profile | `vw-ea888-gen3`, id `cam_adaptation_intake` |

The engine computer learns how far the intake camshaft sits from where the crankshaft says it should be. On the earlier EA888 engines (Gen 1 and 2), an offset beyond about 5° is the accepted sign of a stretched timing chain. This generation reports the same figure, but it is not established that it follows chain wear the same way, and owners often see it stay near zero at high mileage. A figure that grows deserves attention. A small one is not proof of a healthy chain: a rattle on cold starts and the tensioner's inspection port are what settle that.

Common causes: timing chain elongation; chain tensioner; cam adjuster or its control valve; A camshaft or crankshaft sensor reading.

### Exhaust cam adaptation

Reports **Exhaust cam timing has drifted**.

| | |
| --- | --- |
| Counts while | the engine running: `rpm > 500` |
| Measures | the latest value of `abs(cam_adapt_ex)` |
| Verdict | needs 5 seconds in total |
| Advisory, warning, critical | above 3.5°, above 5°, none |
| Profile | `vw-ea888-gen3`, id `cam_adaptation_exhaust` |

The same learned offset for the exhaust camshaft. See the intake side for what it does and does not show.

Common causes: timing chain elongation; chain tensioner; cam adjuster or its control valve.

### Variable valve timing

Reports **Cam timing not following its target**.

| | |
| --- | --- |
| Counts while | driving above 1500 rpm with a warm engine: `rpm > 1500 && coolant_temp > 70` |
| Measures | the 95th percentile of `abs(cam_in_actual - cam_in_target)` |
| Verdict | needs 60 seconds in total |
| Advisory, warning, critical | above 5°, above 8°, none |
| Profile | `vw-ea888-gen3`, id `cam_tracking` |

The variable valve timing adjuster is slow or not reaching position.

Common causes: cam adjuster solenoid (magnet); low or dirty oil; cam adjuster itself.

### Variable valve timing (BMW N55)

Reports **Cam timing not following its target**.

| | |
| --- | --- |
| Counts while | driving above 1500 rpm with a warm engine: `rpm > 1500 && coolant_temp > 70` |
| Measures | the 95th percentile of `cam_in_error` |
| Verdict | needs 60 seconds in total |
| Advisory, warning, critical | above 5°, above 8°, none |
| Profile | `bmw-n55`, id `cam_tracking` |

The engine turns its camshafts with oil pressure to suit speed and load (BMW calls this VANOS). A cam that lags its target costs power and economy and usually ends in a warning light.

Common causes: dirty or sticking VANOS solenoid valves; old or thin oil, or the wrong grade; low oil pressure; A worn VANOS unit.

## Cooling

### Coolant temperature

Reports **Engine running hot**.

| | |
| --- | --- |
| Counts while | the engine running: `rpm > 400` |
| Measures | the highest value of `coolant_temp` |
| Verdict | needs 60 seconds in total |
| Advisory, warning, critical | none, above 113 °C, above 120 °C |
| Profile | `generic-obd2`, id `coolant_overheat` |

Sustained temperatures this high risk head-gasket and turbo damage. Stop and let the engine cool if the gauge or a warning confirms it.

Common causes: low coolant level or a leak; failing water pump or thermostat housing; cooling fan not running; blocked radiator.

### Warm-up time

Reports **Slow to warm up**.

| | |
| --- | --- |
| Counts while | the engine running from cold: `rpm > 400` |
| Measures | the time until `coolant_temp >= 75` holds |
| Verdict | needs 10 minutes in total |
| Advisory, warning, critical | above 18 minutes, above 25 minutes, none |
| Profile | `generic-obd2`, id `warmup_slow` |

An engine that stays cold burns more fuel, wears faster and can hold back boost. Short winter trips can trigger this without a fault.

Common causes: thermostat stuck open; coolant temperature sensor reading low; very short trips in cold weather.

## Lubrication

### Oil temperature

Reports **Oil running hot**.

| | |
| --- | --- |
| Counts while | the engine running: `rpm > 400` |
| Measures | the highest value of `oil_temp` |
| Verdict | needs 60 seconds in total |
| Advisory, warning, critical | none, above 130 °C, above 140 °C |
| Profile | `generic-obd2`, id `oil_overheat` |

Oil this hot thins out and breaks down quickly.

Common causes: sustained high load or towing; low oil level; oil cooler or its coolant supply.

### Oil level

Reports **Oil level low**.

| | |
| --- | --- |
| Counts while | steady driving above 50 km/h with a warm engine: `speed > 50 && coolant_temp > 80 && accel_pedal < 50` |
| Measures | the median of `oil_level - oil_level_min` |
| Verdict | needs 2 minutes in total |
| Advisory, warning, critical | below 5 mm, below 0 mm, none |
| Profile | `vw-ea888-gen3`, id `oil_level_low` |

The oil level sensor in the sump measures the level while the car is driven, and the engine computer works out the lowest level it accepts for the conditions. Below it, the dash asks for oil. The EA888 is known to burn some oil, more as it ages, so a level that keeps falling between oil changes is worth topping up and watching.

Common causes: oil burnt or leaked since the last oil change or top-up (check the dipstick on level ground, engine off for a few minutes); oil consumption from piston rings or the crankcase ventilation (PCV) valve; A leak at the oil filter housing, timing cover or oil pan.

### Oil pressure

Reports **Oil pressure low**.

| | |
| --- | --- |
| Counts while | driving above 2500 rpm with warm oil: `rpm > 2500 && oil_temp > 80` |
| Measures | the lowest value of `oil_pressure` |
| Verdict | skips the first 2 seconds each time the conditions begin; needs 30 seconds in total |
| Advisory, warning, critical | none, below 180 kPa, below 120 kPa |
| Profile | `bmw-n55`, id `oil_pressure_low` |

This engine varies its oil pressure on purpose, so a low figure at idle or when cruising gently is normal. Above 2500 rpm with warm oil it should be well clear of these limits. Stop the engine if the car itself shows an oil pressure warning.

Common causes: low oil level; oil thinned by fuel, or overdue for a change; A failing oil pump or its control valve; A leaking oil filter housing gasket (a known weak point); worn bearings.

## Transmission

### Transmission temperature

Reports **Transmission running hot**.

| | |
| --- | --- |
| Counts while | the engine running: `rpm > 400` |
| Measures | the highest value of `trans_temp` |
| Verdict | needs 2 minutes in total |
| Advisory, warning, critical | none, above 118 °C, above 130 °C |
| Profile | `bmw-n55`, id `trans_temp_high` |

The automatic gearbox normally settles between about 80 and 100 °C. Fluid that runs much hotter ages quickly, and the gearbox will start protecting itself with harsher or delayed shifts.

Common causes: towing, track use or long climbs; old transmission fluid; A blocked or failing transmission cooler or its thermostat; A slipping torque converter clutch.

### Transmission temperature (Volkswagen Tiguan (2018+))

Reports **Transmission running hot**.

| | |
| --- | --- |
| Counts while | the engine running: `rpm > 400` |
| Measures | the highest value of `trans_temp` |
| Verdict | needs 2 minutes in total |
| Advisory, warning, critical | none, above 118 °C, above 130 °C |
| Profile | `vw-tiguan-mk2`, id `trans_temp_high` |

The automatic gearbox normally settles between about 80 and 100 °C. Fluid that runs much hotter ages quickly, and the gearbox starts protecting itself with harsher or delayed shifts.

Common causes: towing, long climbs or stop-and-go in hot weather; old transmission fluid; A blocked or failing transmission cooler; A slipping torque converter clutch.

### Torque converter when cruising

Reports **Torque converter slipping at a steady cruise**.

| | |
| --- | --- |
| Counts while | steady driving above 80 km/h in a high gear: `speed > 80 && accel_pedal > 5 && accel_pedal < 30 && coolant_temp > 70 && gear >= 6` |
| Measures | the 90th percentile of `tcc_slip_abs` |
| Verdict | skips the first 4 seconds each time the conditions begin; needs 2 minutes in total |
| Advisory, warning, critical | above 60 rpm, above 120 rpm, none |
| Profile | `vw-tiguan-mk2`, id `tcc_slip_cruise` |

At a steady speed in a high gear the gearbox locks its torque converter, so the engine and the gearbox turn together and the slip is close to zero. Slip that stays up, or comes and goes, is what a shudder or a hesitation under light throttle looks like in the data. This check only describes the slip; it cannot tell a worn converter from fluid or software.

Common causes: A worn torque converter lock-up clutch (a known fault on this gearbox); old or wrong transmission fluid; transmission software that needs an update; A sticking lock-up control valve.

## Electrical

### Charging voltage

Reports **Charging voltage low**.

| | |
| --- | --- |
| Counts while | the engine above idle speed: `rpm > 1000` |
| Measures | the 90th percentile of `vbat` |
| Verdict | needs 2 minutes in total |
| Advisory, warning, critical | none, below 13.1 V, below 12.6 V |
| Profile | `generic-obd2`, id `charging_low` |

The alternator is not lifting system voltage. Smart charging can hold voltage low for a while, so this looks at the upper end of what was seen.

Common causes: alternator or its regulator; drive belt slipping; battery at end of life; poor ground or battery terminal connection.

### Over-voltage

Reports **Charging voltage too high**.

| | |
| --- | --- |
| Counts while | the engine above idle speed: `rpm > 1000` |
| Measures | the 95th percentile of `vbat` |
| Verdict | needs 2 minutes in total |
| Advisory, warning, critical | none, above 15.4 V, above 16 V |
| Profile | `generic-obd2`, id `charging_high` |

Over-voltage cooks the battery and can damage electronics. Cars that recover energy while slowing down briefly charge near 15 V on purpose, so the limit sits above that.

Common causes: voltage regulator fault; battery sensor fault.

### Battery at rest

Reports **Battery low after standing**.

| | |
| --- | --- |
| Counts while | a start after the car has stood for at least four hours: `1` |
| Measures | the lowest value of `battery_rest` |
| Verdict | needs 2 seconds in total |
| Advisory, warning, critical | below 12.3 V, below 12 V, none |
| Profile | `generic-obd2`, id `battery_rest_low` |

A fully charged battery rests at about 12.6 V once the car has stood for a few hours. Below 12.3 V it is partly discharged; below 12.0 V it is mostly flat, which shortens its life and can leave the car unable to start in cold weather.

Common causes: mostly short trips, so the battery never fully recharges; something drawing current while the car is parked; A battery near the end of its life; A charging fault (see charging voltage).

### Battery while starting

Reports **Battery sags hard while starting**.

| | |
| --- | --- |
| Counts while | an engine start: `1` |
| Measures | the lowest value of `battery_crank` |
| Verdict | needs 2 seconds in total |
| Advisory, warning, critical | below 10.2 V, below 9.6 V, none |
| Profile | `generic-obd2`, id `battery_crank_low` |

The starter draws a lot of current for about a second. A healthy battery holds above about 10 V while it does; one that sags well below that is losing capacity and is the classic sign of a battery about to fail, especially on a cold morning. CANary measures this at the diagnostic socket, so the figure is a little lower than at the battery itself.

Common causes: ageing battery (most batteries last 4 to 6 years); corroded or loose battery or ground cables; very cold weather; A failing starter motor drawing too much.

### Battery charge

Reports **Battery low on charge**.

| | |
| --- | --- |
| Counts while | the start of a drive: `1` |
| Measures | the first value of `battery_soc` |
| Verdict | needs 2 seconds in total |
| Advisory, warning, critical | below 60%, below 50%, none |
| Profile | `vw-mqb`, id `battery_charge_low` |

The battery monitor on the negative terminal counts the charge going in and out. Volkswagen's energy management keeps a healthy battery at about 70 to 85 %; below about 60 % it switches off start-stop and, lower still, comfort features to keep enough for the next start. A battery that keeps starting drives low is being drained while parked, or is not recharged by the kind of driving the car gets, or is near the end of its life.

Common causes: short drives that do not put back what starting took; something drawing current while parked (a dash camera, a module that does not go to sleep); an ageing battery; charging system fault.

## Exhaust

### Catalyst temperature

Reports **Catalyst running hot**.

| | |
| --- | --- |
| Counts while | the engine running: `rpm > 400` |
| Measures | the highest value of `cat_temp` |
| Verdict | needs 60 seconds in total |
| Advisory, warning, critical | none, above 920 °C, above 980 °C |
| Profile | `generic-obd2`, id `catalyst_overheat` |

Very high catalyst temperature usually means unburned fuel is reaching it.

Common causes: misfires; rich mixture; sustained full-load driving.

## Diagnostics

### Self-test history

Reports **Trouble codes were cleared recently**.

| | |
| --- | --- |
| Counts while | the engine running: `rpm > 400` |
| Measures | the latest value of `clr_dist` |
| Verdict | needs 5 seconds in total |
| Advisory, warning, critical | below 80 km, none, none |
| Profile | `generic-obd2`, id `codes_cleared_recently` |

After a clear (or a battery disconnect) the self-tests start over. A fault can be present without a code until they have run again.

Common causes: battery was disconnected or replaced; codes were erased with a scan tool.

## Watched figures

Worked out like a check, drive by drive and week by week with a trend, but never judged: there is
no fair threshold for them, so they are shown on their own and not counted among the checks.

| Figure | Measures | Runs on |
| --- | --- | --- |
| Battery internal resistance | the latest value of `battery_resistance` while `rpm > 400` | Volkswagen Group MQB |
| Oil wear since the oil service | the latest value of `dash_oil_thermal_wear` while `1` | Volkswagen Group MQB |
| Misfires counted, cylinder 1 | the change over the drive in `misfire_life_c1` while `rpm > 400` | Volkswagen EA888 Gen 3 |
| Misfires counted, cylinder 2 | the change over the drive in `misfire_life_c2` while `rpm > 400` | Volkswagen EA888 Gen 3 |
| Misfires counted, cylinder 3 | the change over the drive in `misfire_life_c3` while `rpm > 400` | Volkswagen EA888 Gen 3 |
| Misfires counted, cylinder 4 | the change over the drive in `misfire_life_c4` while `rpm > 400` | Volkswagen EA888 Gen 3 |
| Fuel in the oil | the highest value of `fuel_in_oil` while `rpm > 400` | Volkswagen EA888 Gen 3 |
| Oil pressure above 3000 rpm | the median of `oil_pressure` while `rpm > 3000 && oil_temp > 80` | Volkswagen EA888 Gen 3 |

**Battery internal resistance.** The battery monitor measures the battery's internal resistance during engine starts. It rises slowly as a battery ages; a battery that has climbed well above where it started will struggle on a cold morning first.

**Oil wear since the oil service.** The instrument cluster counts how much the oil has aged since the oil service was last reset: kilometres, weighted up for hot, hard use. It goes back to 0 when the oil service is reset on the dash, which is how Glovebox notices an oil change.

**Misfires counted.** The engine computer keeps a count of misfires per cylinder over the life of the engine. Watching how much each count rises shows which cylinder misfires most, long before a misfire is bad enough to light the check-engine light: a coil, plug or injector on its way out shows up as one cylinder pulling ahead.

**Fuel in the oil.** Direct injection washes a little fuel into the oil on cold starts, and the engine computer estimates how much is there. A drive that gets the oil properly hot boils it off again, and the estimate falls back to 0. A figure that stays up drive after drive means mostly short, cold drives: thinner oil, and a reason to take a longer drive now and then or change the oil sooner.

**Oil pressure above 3000 rpm.** With warm oil above 3000 rpm the EA888's oil pump runs at its high pressure stage. A pressure that falls over months at the same engine speed and oil temperature points to wear or a pump problem.

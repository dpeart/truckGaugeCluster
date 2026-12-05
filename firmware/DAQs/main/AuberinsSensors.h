// How to calculate pressure from voltage
// V = aP+b

// P = Pressure
// V = Voltage
// a = slope
// b = zero pressure intersection

// a= (4.5-0.5)/(75-0)=0.0533
// b = V-aP= 0.5

// 5 BAR sensor: AUBER-P205a
// P = (V-0.5)/0.0533

// Gauge pressure in psi from a 5 bar absolute sensor (used for oil, fuel, boost).
float calculatePressure5BAR(float mV, float ambientBaroPsi);

// 7 BAR sensor: Auber P207
// P=(V-0.5)/0.04
// Gauge pressure in psi; currently unused.
float calculatePressure7PSI(float mV);

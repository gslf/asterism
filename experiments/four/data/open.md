## riassunto

### base · stop

La gara del 12 maggio, spostata per pioggia dal Parco Nord al Palazzetto Blu, mantiene la partenza alle 9.

### svd · stop

La gara del 12 maggio, spostata per pioggia dal Parco Nord al Palazzetto Blu, mantiene la partenza alle 9.

### pca · stop

La gara del 12 maggio, spostata per pioggia dal Parco Nord al Palazzetto Blu, mantiene la partenza alle 9.

### prefetch · stop

La gara del 12 maggio, spostata per pioggia dal Parco Nord al Palazzetto Blu, mantiene la partenza alle 9.

### experts · stop

La gara del 12 maggio, spostata per pioggia dal Parco Nord al Palazzetto Blu, mantiene la partenza alle 9.

## sql

### base · stop

```sql
SELECT cliente, SUM(importo) AS totale
FROM vendite
GROUP BY cliente
HAVING SUM(importo) > 100
ORDER BY totale DESC, cliente ASC;
```

### svd · stop

```sql
SELECT cliente, SUM(importo) AS totale
FROM vendite
GROUP BY cliente
HAVING SUM(importo) > 100
ORDER BY totale DESC, cliente ASC;
```

### pca · stop

```sql
SELECT cliente, SUM(importo) AS totale FROM vendite GROUP BY cliente HAVING SUM(importo) > 100 ORDER BY totale DESC, cliente ASC;
```

### prefetch · stop

```sql
SELECT cliente, SUM(importo) AS totale
FROM vendite
GROUP BY cliente
HAVING SUM(importo) > 100
ORDER BY totale DESC, cliente ASC;
```

### experts · stop

```sql
SELECT cliente, SUM(importo) AS totale
FROM vendite
GROUP BY cliente
HAVING SUM(importo) > 100
ORDER BY totale DESC, cliente ASC;
```

## sconto

### base · stop

80 + 20 = 100. Poi 100 - 20 = 80. Si paga 80 euro.

### svd · stop

80 + 20 = 100; 100 - 20 = 80. Si pagano 80 euro.

### pca · stop

80 × 1,25 = 100; 100 × 0,80 = 80. Il prezzo finale è 80 euro, identico all'originale.

### prefetch · stop

80 + 20 = 100. Poi 100 - 20 = 80. Si paga 80 euro.

### experts · stop

80 × 1,25 = 100; 100 × 0,80 = 80. Si paga 80 euro.

## spiega

### base · stop

La luce viaggia molto più veloce del suono, quindi il lampo arriva ai tuoi occhi prima che il tuono raggiunga le tue orecchie.

### svd · stop

La luce viaggia molto più veloce del suono, quindi il lampo arriva ai tuoi occhi prima che il tuono raggiunga le tue orecchie.

### pca · stop

La luce viaggia molto più veloce del suono, quindi il lampo arriva ai tuoi occhi prima che il rumore del tuono raggiunga le tue orecchie.

### prefetch · stop

La luce viaggia molto più veloce del suono, quindi il lampo arriva ai tuoi occhi prima che il tuono raggiunga le tue orecchie.

### experts · stop

La luce viaggia molto più veloce del suono, quindi il lampo arriva ai tuoi occhi prima che il tuono raggiunga le tue orecchie.


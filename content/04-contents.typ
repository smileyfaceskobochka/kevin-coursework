// Содержание (СТП ВятГУ 102-2004, п. 4.6, пример А.6).
// Заголовок «Содержание» в само содержание не входит. Оформлен вручную
// (не heading): автоматический разрыв страницы у заголовков уровня 1 дал бы
// пустой лист, так как раздел уже начинается с нового листа (main.typ).
#align(center)[
  #set par(first-line-indent: 0em, justify: false)
  #text(weight: "bold")[Содержание]
]
#v(5mm)

#show outline.entry: it => link(
  it.element.location(),
  grid(
    columns: (auto, 1fr, auto),
    column-gutter: 0.5em,
    align: (left + bottom, bottom, right + bottom),
    pad(left: (it.level - 1) * 8mm, it.body()),
    line(
      length: 100%,
      stroke: (paint: black, thickness: 0.45pt, dash: (array: (0.1pt, 2.2pt))),
    ),
    it.page(),
  ),
)

// Содержание должно уместиться на одном листе: 39 строк при интервале
// 0.5em давали 16.17 пт на строку и последняя строка (приложение Б) уходила
// на следующий лист. Интервал 0.45em уменьшает шаг на ~0.7 пт — этого хватает.
#set par(leading: 0.45em)
#outline(title: none, depth: 2)
